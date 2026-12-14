"""Tardis.dev free-sample downloader (SPEC.md section 3).

Free samples exist only for the 1st day of each month and need no API key. ``HEAD``
returns 404 on datasets.tardis.dev, so everything is done with ``GET`` (streamed).

Layout::

    data/raw/<exchange>/<kind>/<SYMBOL>_<YYYY-MM-DD>.csv.gz        complete file
    data/raw/<exchange>/<kind>/<SYMBOL>_<YYYY-MM-DD>.csv.gz.part   partial download
    data/raw/<exchange>/<kind>/<SYMBOL>_<YYYY-MM-DD>.csv.gz.size   expected byte size

Guarantees:

* **Resumable.** Bytes go to ``.part``; a restart sends ``Range: bytes=<n>-`` and appends
  when the server answers 206 with a matching ``Content-Range`` (falls back to a full
  restart on 200).
* **Retries** with exponential backoff on connection errors, timeouts, 429 and 5xx.
  404 and other 4xx fail immediately.
* **Skip-if-present / never re-download a valid file.** A finished file is valid when
  its size equals the total recorded in the ``.size`` sidecar (written only after a
  complete, size-checked download). A finished file without a sidecar is validated
  against the server's total via a 1-byte range ``GET``; it is never re-downloaded
  when the size matches.
* The file is renamed from ``.part`` only after its size equals the server total.

CLI::

    set PYTHONPATH=python
    .venv\\Scripts\\python -m mmml.data.download --symbols BTCUSDT ETHUSDT --start 2024-12 --end 2025-11
"""

from __future__ import annotations

import argparse
import os
import re
import sys
import threading
import time
from concurrent.futures import ThreadPoolExecutor, as_completed
from dataclasses import dataclass
from pathlib import Path
from typing import Callable, Iterable

import requests

BASE_URL = "https://datasets.tardis.dev/v1"
DEFAULT_EXCHANGE = "binance-futures"
DEFAULT_KINDS = ("incremental_book_L2", "trades")
REPO_ROOT = Path(__file__).resolve().parents[3]
DEFAULT_RAW_DIR = REPO_ROOT / "data" / "raw"

CHUNK = 1 << 20  # 1 MiB
RETRYABLE_STATUS = {408, 425, 429, 500, 502, 503, 504}
_CONTENT_RANGE_RE = re.compile(r"bytes (\d+)-(\d+)/(\d+|\*)")


class DownloadError(RuntimeError):
    """Raised when a file cannot be downloaded (after retries, or a non-retryable error)."""


class _Retryable(Exception):
    pass


@dataclass(frozen=True)
class Task:
    exchange: str
    kind: str
    symbol: str
    year: int
    month: int

    @property
    def date_str(self) -> str:
        return f"{self.year:04d}-{self.month:02d}-01"

    @property
    def url(self) -> str:
        return f"{BASE_URL}/{self.exchange}/{self.kind}/{self.year:04d}/{self.month:02d}/01/{self.symbol}.csv.gz"

    def dest(self, raw_dir: Path) -> Path:
        return Path(raw_dir) / self.exchange / self.kind / f"{self.symbol}_{self.date_str}.csv.gz"


def raw_path(raw_dir: Path, exchange: str, kind: str, symbol: str, date_str: str) -> Path:
    """Path of a raw file, ``date_str`` as YYYY-MM-DD."""
    return Path(raw_dir) / exchange / kind / f"{symbol}_{date_str}.csv.gz"


def month_range(start: str, end: str) -> list[tuple[int, int]]:
    """Inclusive list of (year, month) from 'YYYY-MM' to 'YYYY-MM'."""
    y0, m0 = (int(x) for x in start.split("-")[:2])
    y1, m1 = (int(x) for x in end.split("-")[:2])
    out = []
    y, m = y0, m0
    while (y, m) <= (y1, m1):
        out.append((y, m))
        m += 1
        if m == 13:
            y, m = y + 1, 1
    if not out:
        raise ValueError(f"empty month range {start}..{end}")
    return out


def build_tasks(symbols: Iterable[str], start: str, end: str, kinds: Iterable[str] = DEFAULT_KINDS,
                exchange: str = DEFAULT_EXCHANGE) -> list[Task]:
    return [Task(exchange, k, s, y, m) for (y, m) in month_range(start, end) for s in symbols for k in kinds]


def _parse_content_range(value: str | None) -> tuple[int, int, int | None] | None:
    if not value:
        return None
    mt = _CONTENT_RANGE_RE.match(value.strip())
    if not mt:
        return None
    total = None if mt.group(3) == "*" else int(mt.group(3))
    return int(mt.group(1)), int(mt.group(2)), total


def _sidecar(dest: Path) -> Path:
    return dest.with_name(dest.name + ".size")


def _part(dest: Path) -> Path:
    return dest.with_name(dest.name + ".part")


class Downloader:
    """Downloads :class:`Task` objects. ``session`` only needs a requests-like ``get``."""

    def __init__(self, raw_dir: Path = DEFAULT_RAW_DIR, session=None, retries: int = 8,
                 backoff: float = 2.0, max_backoff: float = 60.0, timeout: float = 60.0,
                 sleep: Callable[[float], None] = time.sleep, log: Callable[[str], None] | None = None):
        self.raw_dir = Path(raw_dir)
        self.session = session if session is not None else requests.Session()
        self.retries = retries
        self.backoff = backoff
        self.max_backoff = max_backoff
        self.timeout = timeout
        self.sleep = sleep
        self.log = log or (lambda s: print(s, flush=True))
        self._lock = threading.Lock()
        self.bytes_downloaded = 0

    # -- HTTP helpers -------------------------------------------------------------------
    def _get(self, url: str, headers: dict | None = None):
        try:
            resp = self.session.get(url, headers=headers or {}, stream=True, timeout=self.timeout)
        except (requests.ConnectionError, requests.Timeout) as e:
            raise _Retryable(f"{type(e).__name__}: {e}") from e
        if resp.status_code in RETRYABLE_STATUS:
            resp.close()
            raise _Retryable(f"HTTP {resp.status_code}")
        return resp

    def _with_retries(self, what: str, fn):
        delay = self.backoff
        for attempt in range(1, self.retries + 1):
            try:
                return fn()
            except _Retryable as e:
                if attempt == self.retries:
                    raise DownloadError(f"{what}: giving up after {attempt} attempts ({e})") from e
                self.log(f"  retry {attempt}/{self.retries - 1} for {what} in {delay:.0f}s ({e})")
                self.sleep(delay)
                delay = min(delay * 2, self.max_backoff)
        raise AssertionError("unreachable")

    def remote_size(self, url: str) -> int:
        """Total size via a 1-byte ranged GET (HEAD is not supported by the server)."""

        def attempt() -> int:
            resp = self._get(url, {"Range": "bytes=0-0"})
            try:
                if resp.status_code == 206:
                    cr = _parse_content_range(resp.headers.get("Content-Range"))
                    if cr and cr[2] is not None:
                        return cr[2]
                    raise DownloadError(f"{url}: 206 without a usable Content-Range")
                if resp.status_code == 200 and resp.headers.get("Content-Length"):
                    return int(resp.headers["Content-Length"])
                raise DownloadError(f"{url}: HTTP {resp.status_code} while probing size")
            finally:
                resp.close()

        return self._with_retries(f"size probe {url}", attempt)

    # -- main entry ---------------------------------------------------------------------
    def fetch(self, task: Task) -> tuple[str, Path]:
        """Download one task. Returns (status, path); status in {'skipped', 'downloaded', 'validated'}."""
        dest = task.dest(self.raw_dir)
        dest.parent.mkdir(parents=True, exist_ok=True)
        side, part = _sidecar(dest), _part(dest)

        if dest.exists():
            size = dest.stat().st_size
            if side.exists():
                expected = int(side.read_text().strip())
                if size == expected:
                    return "skipped", dest
                raise DownloadError(
                    f"{dest}: size {size} != recorded {expected}; delete it (and {side.name}) to re-download")
            expected = self.remote_size(task.url)
            if size == expected:
                side.write_text(str(expected))
                return "validated", dest
            raise DownloadError(f"{dest}: size {size} != remote {expected}; delete it to re-download")

        total = self._with_retries(task.url, lambda: self._download_part(task.url, part))
        os.replace(part, dest)
        side.write_text(str(total))
        return "downloaded", dest

    def _download_part(self, url: str, part: Path) -> int:
        """One attempt: resume ``part`` and return the total size once it is complete."""
        have = part.stat().st_size if part.exists() else 0
        headers = {"Range": f"bytes={have}-"} if have else {}
        resp = self._get(url, headers)
        try:
            if resp.status_code == 416 and have:
                # Requested range starts at/after EOF: the part may already be complete.
                cr = _parse_content_range(resp.headers.get("Content-Range"))
                total = cr[2] if cr else None
                if total is None:
                    resp.close()
                    total = self.remote_size(url)
                if have == total:
                    return total
                self.log(f"  {part.name}: part size {have} > remote {total}; restarting")
                part.unlink()
                raise _Retryable("corrupt part file")
            if resp.status_code == 206:
                cr = _parse_content_range(resp.headers.get("Content-Range"))
                if cr is None or cr[0] != have or cr[2] is None:
                    raise DownloadError(f"{url}: unexpected Content-Range {resp.headers.get('Content-Range')!r}")
                total, mode = cr[2], "ab"
            elif resp.status_code == 200:
                if have:
                    self.log(f"  {part.name}: server ignored Range, restarting from 0")
                cl = resp.headers.get("Content-Length")
                total, mode, have = (int(cl) if cl else None), "wb", 0
            else:
                raise DownloadError(f"{url}: HTTP {resp.status_code}")

            try:
                with open(part, mode) as f:
                    for chunk in resp.iter_content(CHUNK):
                        if chunk:
                            f.write(chunk)
                            have += len(chunk)
                            with self._lock:
                                self.bytes_downloaded += len(chunk)
            except requests.RequestException as e:  # ChunkedEncodingError, ConnectionError, timeouts
                raise _Retryable(f"stream interrupted at {have} bytes: {e}") from e
        finally:
            resp.close()

        if total is None:
            total = have
        if have != total:
            raise _Retryable(f"short read: {have}/{total} bytes")
        return total


def run(tasks: list[Task], downloader: Downloader, workers: int = 4) -> dict[str, list]:
    results: dict[str, list] = {"skipped": [], "downloaded": [], "validated": [], "failed": []}
    t0 = time.perf_counter()
    stop = threading.Event()

    def progress():
        while not stop.wait(30):
            mb = downloader.bytes_downloaded / 1e6
            el = time.perf_counter() - t0
            print(f"[progress] {mb:,.0f} MB in {el:,.0f}s ({mb / max(el, 1e-9):.1f} MB/s)", flush=True)

    th = threading.Thread(target=progress, daemon=True)
    th.start()
    try:
        with ThreadPoolExecutor(max_workers=max(1, workers)) as ex:
            futs = {ex.submit(downloader.fetch, t): t for t in tasks}
            done = 0
            for fut in as_completed(futs):
                t = futs[fut]
                done += 1
                try:
                    status, path = fut.result()
                    results[status].append(path)
                    size = path.stat().st_size / 1e6
                    print(f"[{done}/{len(tasks)}] {status:10s} {path.name} ({t.kind}, {size:,.1f} MB)", flush=True)
                except Exception as e:  # report every failure, keep going with the rest
                    results["failed"].append((t, repr(e)))
                    print(f"[{done}/{len(tasks)}] FAILED     {t.url}: {e}", flush=True)
    finally:
        stop.set()
    el = time.perf_counter() - t0
    print(f"done in {el:,.1f}s: {len(results['downloaded'])} downloaded, {len(results['validated'])} validated, "
          f"{len(results['skipped'])} skipped, {len(results['failed'])} failed; "
          f"{downloader.bytes_downloaded / 1e6:,.0f} MB transferred", flush=True)
    return results


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description="Download Tardis.dev free samples (1st of each month).")
    ap.add_argument("--symbols", nargs="+", default=["BTCUSDT", "ETHUSDT"])
    ap.add_argument("--start", required=True, help="first month, YYYY-MM")
    ap.add_argument("--end", required=True, help="last month, YYYY-MM (inclusive)")
    ap.add_argument("--kinds", nargs="+", default=list(DEFAULT_KINDS))
    ap.add_argument("--exchange", default=DEFAULT_EXCHANGE)
    ap.add_argument("--raw-dir", type=Path, default=DEFAULT_RAW_DIR)
    ap.add_argument("--workers", type=int, default=4)
    ap.add_argument("--retries", type=int, default=8)
    args = ap.parse_args(argv)

    tasks = build_tasks(args.symbols, args.start, args.end, args.kinds, args.exchange)
    print(f"{len(tasks)} files -> {args.raw_dir}", flush=True)
    res = run(tasks, Downloader(args.raw_dir, retries=args.retries), args.workers)
    return 1 if res["failed"] else 0


if __name__ == "__main__":
    sys.exit(main())
