"""Convert Tardis CSV.gz (incremental_book_L2 + trades) to ``.evt`` (SPEC.md section 3.1).

Per symbol-day:

1. Stream each csv.gz with ``pyarrow.csv.open_csv`` (only the needed columns, explicit
   types). Every chunk is validated and turned into ``EVENT_DTYPE`` rows:
   prices and quantities become integer ticks / lots via ``rint(x / step)`` with an
   exactness check ``|x/step - rint(x/step)| < 1e-6``; violations raise
   :class:`MalformedDataError` with the file line number.
2. Converted chunks are spilled, in source order (all book rows, then all trade rows), to
   a temporary file next to the output; only ``local_ts`` (8 B/event) stays in RAM.
3. A single ``np.argsort(local_ts, kind="stable")`` orders them. Because book rows precede
   trade rows, ties on ``local_ts`` keep book-before-trade and the original file order
   within each source.
4. ``flags``: bit0 = snapshot row (book only); bit1 = last row of a run of equal
   ``(local_ts, type)`` in the sorted output. Both are computed blockwise.
5. The output is written in blocks gathered from the spill file (one sequential read per
   source per block when the sources are sorted; a memmap fallback for scattered indices).
   Private memory is ~3 x 8 B/event (local_ts, permutation, sort buffer): ~5.4 GiB for the
   largest day (219M events) versus ~14 GiB for an all-in-RAM design.

Nothing is dropped silently: nulls, unknown sides, wrong symbols, negative timestamps,
non-positive prices, negative amounts, zero trade amounts and off-grid values all raise.

Crossed-book checking (SPEC 3.1) is NOT done here; it needs a full book replay and is
done by the C++ engine in M2.

A per-file ``<SYMBOL>_<YYYYMMDD>.stats.json`` sidecar records the source statistics
(sortedness, feed latency, grid checks) used by :mod:`mmml.data.summary`.

CLI::

    set PYTHONPATH=python
    .venv\\Scripts\\python -m mmml.data.convert [--symbols BTCUSDT ETHUSDT] [--dates 2025-06-01 ...] [--force]
"""

from __future__ import annotations

import argparse
import json
import sys
import time
from concurrent.futures import ProcessPoolExecutor, as_completed
from dataclasses import asdict, dataclass, field
from pathlib import Path
from typing import Callable

import numpy as np
import pyarrow as pa
import pyarrow.csv as pacsv

from .download import DEFAULT_EXCHANGE, REPO_ROOT
from .evt import (EVENT_DTYPE, FLAG_BATCH_LAST, FLAG_SNAPSHOT, TYPE_BOOK, TYPE_TRADE, EvtHeader)

DEFAULT_RAW_DIR = REPO_ROOT / "data" / "raw"
DEFAULT_OUT_DIR = REPO_ROOT / "data" / "bin"

# (tick_size, lot_size). Verified empirically on all 24 symbol-days in M1 (see the stats sidecars).
INSTRUMENTS: dict[str, tuple[float, float]] = {
    "BTCUSDT": (0.1, 0.001),
    "ETHUSDT": (0.01, 0.001),
}
GRID_TOL = 1e-6
BOOK_KIND = "incremental_book_L2"
TRADE_KIND = "trades"
BOOK_SIDES = {"bid": 0, "ask": 1}
TRADE_SIDES = {"buy": 0, "sell": 1}
WRITE_BLOCK = 1 << 21  # events per gathered output block (64 MiB)
LAT_SAMPLE_STRIDE = 32  # every 32nd row feeds the feed-latency percentiles
GATHER_SLACK = 4096  # extra rows a dense sequential read may skip over


class MalformedDataError(ValueError):
    """Raised for any input row that cannot be converted exactly."""


@dataclass
class SourceStats:
    path: str
    rows: int = 0
    snapshot_rows: int = 0
    snapshot_blocks: int = 0
    zero_qty_rows: int = 0
    local_inversions: int = 0  # count of i with local_ts[i] < local_ts[i-1] in file order
    exch_inversions: int = 0
    max_local_backstep_us: int = 0  # largest local_ts[i-1] - local_ts[i]
    latency_min_us: int | None = None  # local_ts - exch_ts
    latency_max_us: int | None = None
    latency_negative_rows: int = 0
    latency_sum_us: int = 0
    price_tick_gcd: int = 0  # gcd of all price_ticks (1 => grid not coarser than tick)
    qty_lot_gcd: int = 0  # gcd of all nonzero qty_lots
    price_off_10x_rows: int = 0  # rows whose price is not a multiple of 10 ticks
    qty_off_10x_rows: int = 0  # rows whose nonzero qty is not a multiple of 10 lots
    max_grid_err_price: float = 0.0
    max_grid_err_qty: float = 0.0
    first_local_ts_us: int | None = None
    last_local_ts_us: int | None = None
    _prev_local: int | None = field(default=None, repr=False)
    _prev_exch: int | None = field(default=None, repr=False)
    _prev_snap: bool = field(default=False, repr=False)

    def public(self) -> dict:
        return {k: v for k, v in asdict(self).items() if not k.startswith("_")}


# ------------------------------------------------------------------------------- helpers
def date_compact(date_str: str) -> int:
    """'2025-06-01' -> 20250601."""
    return int(date_str.replace("-", ""))


def evt_path(out_dir: Path, symbol: str, date_str: str) -> Path:
    return Path(out_dir) / f"{symbol}_{date_compact(date_str)}.evt"


def stats_path(evt: Path) -> Path:
    return evt.with_suffix(".stats.json")


def raw_paths(raw_dir: Path, symbol: str, date_str: str, exchange: str = DEFAULT_EXCHANGE) -> tuple[Path, Path]:
    base = Path(raw_dir) / exchange
    return (base / BOOK_KIND / f"{symbol}_{date_str}.csv.gz", base / TRADE_KIND / f"{symbol}_{date_str}.csv.gz")


def to_grid(x: np.ndarray, step: float, what: str, path: Path, line0: int) -> tuple[np.ndarray, float]:
    """Map floats to integer multiples of ``step``; raise if any value is off the grid.

    ``line0`` is the file line number of ``x[0]`` (for the error message).
    Returns (int64 array, max abs grid error).
    """
    q = x / step
    r = np.rint(q)
    err = np.abs(q - r)
    max_err = float(err.max()) if len(err) else 0.0
    if not max_err < GRID_TOL:  # also catches NaN
        bad = ~(err < GRID_TOL)
        i = int(np.argmax(bad))
        raise MalformedDataError(
            f"{path}: line {line0 + i}: {what} {float(x[i])!r} is not a multiple of {step} "
            f"(x/step = {float(q[i])!r}, |err| = {err[i]:.3g} >= {GRID_TOL}); {int(bad.sum())} such rows in this chunk")
    return r.astype(np.int64), max_err


def _side_codes(arr: pa.Array, mapping: dict[str, int], path: Path, line0: int) -> np.ndarray:
    if isinstance(arr, pa.ChunkedArray):
        arr = arr.combine_chunks()
    if not pa.types.is_dictionary(arr.type):
        arr = arr.dictionary_encode()
    lut = np.array([mapping.get(v, 255) for v in arr.dictionary.to_pylist()], dtype=np.uint8)
    codes = lut[arr.indices.to_numpy(zero_copy_only=False)] if len(lut) else np.zeros(0, np.uint8)
    if len(codes) != len(arr) or (codes == 255).any():
        i = int(np.argmax(codes == 255)) if len(codes) else 0
        raise MalformedDataError(f"{path}: line {line0 + i}: unknown side {arr[i].as_py()!r} "
                                 f"(expected one of {sorted(mapping)})")
    return codes


def _col_types(kind: str) -> dict[str, pa.DataType]:
    t = {
        "symbol": pa.dictionary(pa.int32(), pa.string()),
        "timestamp": pa.int64(),
        "local_timestamp": pa.int64(),
        "side": pa.dictionary(pa.int32(), pa.string()),
        "price": pa.float64(),
        "amount": pa.float64(),
    }
    if kind == BOOK_KIND:
        t["is_snapshot"] = pa.bool_()
    return t


def _gcd_reduce(a: np.ndarray, acc: int) -> int:
    if len(a) == 0:
        return acc
    return int(np.gcd(np.gcd.reduce(a), acc))


def read_source(path: Path, kind: str, symbol: str, tick: float, lot: float, block_size: int = 64 << 20,
                sink: Callable[[np.ndarray], None] | None = None) -> tuple[list[np.ndarray], SourceStats]:
    """Stream one csv.gz into EVENT_DTYPE chunks (file order) plus statistics.

    Chunks are passed to ``sink`` if given (and an empty list is returned), else collected and returned.
    """
    path = Path(path)
    is_book = kind == BOOK_KIND
    types = _col_types(kind)
    sides = BOOK_SIDES if is_book else TRADE_SIDES
    reader = pacsv.open_csv(
        pa.input_stream(str(path), compression="gzip" if path.suffix == ".gz" else None),
        read_options=pacsv.ReadOptions(block_size=block_size, use_threads=True),
        convert_options=pacsv.ConvertOptions(column_types=types, include_columns=list(types),
                                             strings_can_be_null=False, quoted_strings_can_be_null=False),
    )
    st = SourceStats(path=str(path))
    chunks: list[np.ndarray] = []
    line0 = 2  # line 1 is the header
    for batch in reader:
        n = batch.num_rows
        if n == 0:
            continue
        for name in types:
            nc = batch.column(name).null_count
            if nc:
                raise MalformedDataError(f"{path}: {nc} empty/unparseable values in column {name!r} "
                                         f"in lines {line0}..{line0 + n - 1}")
        syms = batch.column("symbol")
        bad_syms = set(syms.dictionary.to_pylist()) - {symbol} if pa.types.is_dictionary(syms.type) else set()
        if bad_syms:
            raise MalformedDataError(f"{path}: unexpected symbol(s) {sorted(bad_syms)} (expected {symbol})")

        exch = batch.column("timestamp").to_numpy()
        local = batch.column("local_timestamp").to_numpy()
        price = batch.column("price").to_numpy()
        amount = batch.column("amount").to_numpy()
        for name, a in (("timestamp", exch), ("local_timestamp", local)):
            if (a < 0).any():
                i = int(np.argmax(a < 0))
                raise MalformedDataError(f"{path}: line {line0 + i}: negative {name} {a[i]}")
        if not (price > 0).all():
            i = int(np.argmax(~(price > 0)))
            raise MalformedDataError(f"{path}: line {line0 + i}: non-positive price {price[i]!r}")
        if not (amount >= 0).all():
            i = int(np.argmax(~(amount >= 0)))
            raise MalformedDataError(f"{path}: line {line0 + i}: negative amount {amount[i]!r}")
        if not is_book and not (amount > 0).all():
            i = int(np.argmax(~(amount > 0)))
            raise MalformedDataError(f"{path}: line {line0 + i}: zero trade amount")

        ticks, perr = to_grid(price, tick, "price", path, line0)
        lots, qerr = to_grid(amount, lot, "amount", path, line0)
        if ticks.max() > np.iinfo(np.int32).max:
            raise MalformedDataError(f"{path}: price_ticks {ticks.max()} overflows int32")

        ev = np.zeros(n, EVENT_DTYPE)
        ev["local_ts_us"] = local
        ev["exch_ts_us"] = exch
        ev["qty_lots"] = lots
        ev["price_ticks"] = ticks
        ev["type"] = TYPE_BOOK if is_book else TYPE_TRADE
        ev["side"] = _side_codes(batch.column("side"), sides, path, line0)
        if is_book:
            snap = batch.column("is_snapshot").to_numpy(zero_copy_only=False).astype(bool)
            ev["flags"] = np.where(snap, FLAG_SNAPSHOT, 0).astype(np.uint8)
            st.snapshot_rows += int(snap.sum())
            prev = np.empty(n, bool)
            prev[0] = st._prev_snap
            prev[1:] = snap[:-1]
            st.snapshot_blocks += int((snap & ~prev).sum())
            st._prev_snap = bool(snap[-1])
        if sink is None:
            chunks.append(ev)
        else:
            sink(ev)

        # ---- statistics
        st.rows += n
        st.zero_qty_rows += int((lots == 0).sum())
        for a, attr, prev_attr in ((local, "local_inversions", "_prev_local"), (exch, "exch_inversions", "_prev_exch")):
            p = getattr(st, prev_attr)
            d = np.diff(a) if p is None else np.diff(a, prepend=p)
            setattr(st, attr, getattr(st, attr) + int((d < 0).sum()))
            if attr == "local_inversions" and len(d) and d.min() < 0:
                st.max_local_backstep_us = max(st.max_local_backstep_us, int(-d.min()))
            setattr(st, prev_attr, int(a[-1]))
        lat = local - exch
        st.latency_min_us = int(lat.min()) if st.latency_min_us is None else min(st.latency_min_us, int(lat.min()))
        st.latency_max_us = int(lat.max()) if st.latency_max_us is None else max(st.latency_max_us, int(lat.max()))
        st.latency_negative_rows += int((lat < 0).sum())
        st.latency_sum_us += int(lat.sum())
        st.price_tick_gcd = _gcd_reduce(ticks, st.price_tick_gcd)
        nz = lots[lots != 0]
        st.qty_lot_gcd = _gcd_reduce(nz, st.qty_lot_gcd)
        st.price_off_10x_rows += int((ticks % 10 != 0).sum())
        st.qty_off_10x_rows += int((nz % 10 != 0).sum())
        st.max_grid_err_price = max(st.max_grid_err_price, perr)
        st.max_grid_err_qty = max(st.max_grid_err_qty, qerr)
        lmin, lmax = int(local.min()), int(local.max())
        st.first_local_ts_us = lmin if st.first_local_ts_us is None else min(st.first_local_ts_us, lmin)
        st.last_local_ts_us = lmax if st.last_local_ts_us is None else max(st.last_local_ts_us, lmax)
        line0 += n
    if st.rows == 0:
        raise MalformedDataError(f"{path}: no data rows")
    return chunks, st


def _concat_release(parts: list[np.ndarray]) -> np.ndarray:
    """Concatenate into one array, releasing each part after it is copied (bounded working set)."""
    out = np.empty(sum(len(p) for p in parts), parts[0].dtype if parts else np.int64)
    pos = 0
    while parts:
        p = parts.pop(0)
        out[pos:pos + len(p)] = p
        pos += len(p)
    return out


class _SpillReader:
    """Gathers rows of the source-order spill file. A group of indices that is dense within its
    [min, max] span (always the case for sorted sources) is read with one sequential read; scattered
    indices fall back to a read-only memmap."""

    def __init__(self, path: Path, n: int):
        self.path, self.n = Path(path), n
        self.fh = open(self.path, "rb")
        self.mm = None
        self.dense_reads = self.mmap_reads = 0

    def gather(self, j: np.ndarray, n_book: int) -> np.ndarray:
        out = np.empty(len(j), EVENT_DTYPE)
        is_trade = j >= n_book
        for sel in (~is_trade, is_trade):
            pos = np.flatnonzero(sel)
            if not len(pos):
                continue
            g = j[pos]
            lo, hi = int(g.min()), int(g.max())
            if hi - lo + 1 <= 4 * len(g) + GATHER_SLACK:
                self.fh.seek(lo * EVENT_DTYPE.itemsize)
                span = np.fromfile(self.fh, EVENT_DTYPE, count=hi - lo + 1)
                out[pos] = span[g - lo]
                self.dense_reads += 1
            else:
                if self.mm is None:
                    self.mm = np.memmap(self.path, dtype=EVENT_DTYPE, mode="r", shape=(self.n,))
                out[pos] = self.mm[g]
                self.mmap_reads += 1
        return out

    def close(self) -> None:
        self.fh.close()
        if self.mm is not None:
            self.mm._mmap.close()  # release the mapping so the file can be deleted on Windows
            self.mm = None


def write_sorted(path: Path, src: "_SpillReader", idx: np.ndarray, local: np.ndarray, n_book: int,
                 hdr: EvtHeader) -> tuple[int, int]:
    """Write the spill rows in ``idx`` order (spill = events in source order: book rows then trade rows).

    Sets ``FLAG_BATCH_LAST`` from ``local`` (local_ts in source order) and the row type
    (``idx >= n_book`` is a trade) without materialising any full-length sorted copy.
    Returns (n_batches, snapshot_runs_in_sorted_order).
    """
    path = Path(path)
    path.parent.mkdir(parents=True, exist_ok=True)
    tmp = path.with_name(path.name + ".tmp")
    n = len(idx)
    n_batches = snap_runs = 0
    prev_snap = False
    with open(tmp, "wb") as f:
        f.write(hdr.pack())
        for s in range(0, n, WRITE_BLOCK):
            m = min(WRITE_BLOCK, n - s)
            j = idx[s:min(s + m + 1, n)]  # one look-ahead row to close the block's last batch
            ts_b, ty_b = local[j], j >= n_book
            if (np.diff(ts_b) < 0).any():
                raise AssertionError("argsort produced an unsorted sequence")
            last = np.ones(m, bool)  # the very last row of the file stays True
            last[:len(j) - 1] = (ts_b[1:] != ts_b[:-1]) | (ty_b[1:] != ty_b[:-1])
            blk = src.gather(j[:m], n_book)
            blk["flags"] |= np.where(last, FLAG_BATCH_LAST, 0).astype(np.uint8)
            snap = (blk["flags"] & FLAG_SNAPSHOT) != 0
            snap_runs += int(snap[0] and not prev_snap) + int((snap[1:] & ~snap[:-1]).sum())
            prev_snap = bool(snap[-1])
            n_batches += int(last.sum())
            blk.tofile(f)
    tmp.replace(path)
    return n_batches, snap_runs


def peak_memory() -> dict:
    """Process peaks: working set (incl. mapped file pages) and private commit (Windows); max RSS (POSIX)."""
    try:
        if sys.platform == "win32":
            import ctypes
            from ctypes import wintypes

            class PMC(ctypes.Structure):
                _fields_ = [("cb", wintypes.DWORD), ("PageFaultCount", wintypes.DWORD)] + [
                    (n, ctypes.c_size_t) for n in (
                        "PeakWorkingSetSize", "WorkingSetSize", "QuotaPeakPagedPoolUsage", "QuotaPagedPoolUsage",
                        "QuotaPeakNonPagedPoolUsage", "QuotaNonPagedPoolUsage", "PagefileUsage", "PeakPagefileUsage")]

            pmc = PMC()
            pmc.cb = ctypes.sizeof(PMC)
            k32 = ctypes.WinDLL("kernel32")
            k32.GetCurrentProcess.restype = wintypes.HANDLE
            psapi = ctypes.WinDLL("psapi")
            psapi.GetProcessMemoryInfo.argtypes = [wintypes.HANDLE, ctypes.POINTER(PMC), wintypes.DWORD]
            if psapi.GetProcessMemoryInfo(k32.GetCurrentProcess(), ctypes.byref(pmc), pmc.cb):
                return {"peak_working_set": int(pmc.PeakWorkingSetSize), "peak_private": int(pmc.PeakPagefileUsage)}
            return {}
        import resource
        return {"peak_working_set": int(resource.getrusage(resource.RUSAGE_SELF).ru_maxrss) * 1024}
    except Exception:
        return {}


def _input_fingerprint(*paths: Path) -> dict:
    """{path: [size, mtime_ns]}: the .evt is up to date iff this matches its stats sidecar."""
    return {str(p): [p.stat().st_size, p.stat().st_mtime_ns] for p in paths}


def convert_day(symbol: str, date_str: str, raw_dir: Path = DEFAULT_RAW_DIR, out_dir: Path = DEFAULT_OUT_DIR,
                tick: float | None = None, lot: float | None = None, force: bool = False,
                exchange: str = DEFAULT_EXCHANGE, block_size: int = 64 << 20) -> dict:
    """Convert one symbol-day. Returns the stats dict (also written next to the .evt)."""
    if tick is None or lot is None:
        if symbol not in INSTRUMENTS:
            raise KeyError(f"no tick/lot configured for {symbol}; pass tick and lot")
        tick, lot = INSTRUMENTS[symbol]
    book_p, trade_p = raw_paths(raw_dir, symbol, date_str, exchange)
    for p in (book_p, trade_p):
        if not p.exists():
            raise FileNotFoundError(p)
    out = evt_path(out_dir, symbol, date_str)
    sp = stats_path(out)
    inputs = _input_fingerprint(book_p, trade_p)
    if not force and out.exists() and sp.exists():
        old = json.loads(sp.read_text())
        if (old.get("inputs") == inputs and old.get("tick_size") == tick and old.get("lot_size") == lot
                and out.stat().st_size == 64 + 32 * old["n_events"]):
            return {"skipped": True, **old}

    t0 = time.perf_counter()
    # Pass 1: validate + convert, spilling source-order events to disk; keep only local_ts in RAM.
    src_tmp = out.with_name(out.name + ".src.tmp")
    out.parent.mkdir(parents=True, exist_ok=True)
    local_parts: list[np.ndarray] = []
    lat_samples: list[np.ndarray] = []

    try:
        with open(src_tmp, "wb") as fsrc:
            def sink(ev: np.ndarray) -> None:
                ev.tofile(fsrc)
                local_parts.append(ev["local_ts_us"].copy())
                lat_samples.append(ev["local_ts_us"][::LAT_SAMPLE_STRIDE] - ev["exch_ts_us"][::LAT_SAMPLE_STRIDE])

            _, bst = read_source(book_p, BOOK_KIND, symbol, tick, lot, block_size, sink)
            t_book = time.perf_counter() - t0
            _, tst = read_source(trade_p, TRADE_KIND, symbol, tick, lot, block_size, sink)
        t_read = time.perf_counter() - t0
        pa.default_memory_pool().release_unused()  # return arrow's cached CSV buffers

        lat = np.concatenate(lat_samples)
        lat_pct = {f"p{q}": float(np.percentile(lat, q)) for q in (1, 50, 99, 99.9)}
        del lat, lat_samples

        # Pass 2: stable sort of local_ts (book rows precede trades -> book-before-trade on ties), gather, write.
        n_book, n = bst.rows, bst.rows + tst.rows
        local = _concat_release(local_parts)
        idx = np.argsort(local, kind="stable")
        src = _SpillReader(src_tmp, n)
        hdr = EvtHeader(date_compact(date_str), symbol, float(tick), float(lot), n)
        try:
            n_batches, snapshot_runs_sorted = write_sorted(out, src, idx, local, n_book, hdr)
        finally:
            src.close()
        gather = {"dense_reads": src.dense_reads, "mmap_reads": src.mmap_reads}
        del idx, local
    finally:
        src_tmp.unlink(missing_ok=True)
    elapsed = time.perf_counter() - t0

    stats = {
        "symbol": symbol, "date": date_str, "evt": str(out), "tick_size": tick, "lot_size": lot,
        "inputs": inputs,
        "n_events": n, "n_book": bst.rows, "n_trades": tst.rows, "n_batches": n_batches,
        "snapshot_runs_sorted": snapshot_runs_sorted,
        "feed_latency_sampled_us": lat_pct,
        "book": bst.public(), "trades": tst.public(),
        "seconds": {"read_book": round(t_book, 2), "read_total": round(t_read, 2), "total": round(elapsed, 2)},
        "gather": gather,
        "process_memory_bytes": peak_memory(),
    }
    sp.write_text(json.dumps(stats, indent=2))
    return stats


def discover_days(raw_dir: Path, symbols: list[str] | None, exchange: str = DEFAULT_EXCHANGE) -> list[tuple[str, str]]:
    """(symbol, YYYY-MM-DD) pairs that have a book file. Missing trade files raise later in convert_day."""
    out = []
    for p in sorted((Path(raw_dir) / exchange / BOOK_KIND).glob("*.csv.gz")):
        sym, date_str = p.name[: -len(".csv.gz")].rsplit("_", 1)
        if symbols is None or sym in symbols:
            out.append((sym, date_str))
    return out


def _fmt(stats: dict) -> str:
    if stats.get("skipped"):
        return f"skipped (up to date): {stats['n_events']:,} events"
    pm = stats.get("process_memory_bytes") or {}
    mem = "".join(f", {k} {v / 2**30:.2f} GiB" for k, v in pm.items())
    return (f"{stats['n_events']:,} events ({stats['n_book']:,} book, {stats['n_trades']:,} trades), "
            f"{stats['seconds']['total']:.1f}s{mem}")


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description="Convert Tardis CSV.gz to .evt (SPEC 3.1).")
    ap.add_argument("--symbols", nargs="+", default=None)
    ap.add_argument("--dates", nargs="+", default=None, help="YYYY-MM-DD; default: all days found in raw dir")
    ap.add_argument("--raw-dir", type=Path, default=DEFAULT_RAW_DIR)
    ap.add_argument("--out-dir", type=Path, default=DEFAULT_OUT_DIR)
    ap.add_argument("--exchange", default=DEFAULT_EXCHANGE)
    ap.add_argument("--force", action="store_true", help="reconvert even if the .evt is up to date")
    ap.add_argument("--workers", type=int, default=1, choices=[1, 2], help="days converted in parallel (max 2)")
    args = ap.parse_args(argv)

    days = discover_days(args.raw_dir, args.symbols, args.exchange)
    if args.dates:
        days = [d for d in days if d[1] in set(args.dates)]
    if not days:
        print("no input days found", file=sys.stderr)
        return 1
    print(f"converting {len(days)} symbol-days -> {args.out_dir}", flush=True)
    t0 = time.perf_counter()
    failures = []
    kw = dict(raw_dir=args.raw_dir, out_dir=args.out_dir, force=args.force, exchange=args.exchange)
    if args.workers == 1:
        for sym, d in days:
            try:
                print(f"{sym} {d}: {_fmt(convert_day(sym, d, **kw))}", flush=True)
            except Exception as e:
                failures.append((sym, d, repr(e)))
                print(f"{sym} {d}: FAILED {e}", flush=True)
    else:
        with ProcessPoolExecutor(max_workers=args.workers) as ex:
            futs = {ex.submit(convert_day, sym, d, **kw): (sym, d) for sym, d in days}
            for fut in as_completed(futs):
                sym, d = futs[fut]
                try:
                    print(f"{sym} {d}: {_fmt(fut.result())}", flush=True)
                except Exception as e:
                    failures.append((sym, d, repr(e)))
                    print(f"{sym} {d}: FAILED {e}", flush=True)
    pm = peak_memory()
    print(f"done in {time.perf_counter() - t0:.1f}s; {len(failures)} failures; "
          + ", ".join(f"{k} {v / 2**30:.2f} GiB" for k, v in pm.items()), flush=True)
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
