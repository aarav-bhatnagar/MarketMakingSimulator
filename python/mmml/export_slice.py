"""Export the browser demo's market slice (SPEC §10 C, M11).

    PYTHONPATH=python .venv/Scripts/python -m mmml.export_slice [--minutes 16] [--no-signal]

Writes to site/public/sim/ (GITIGNORED: the Tardis terms of service, clauses 9.2 and 9.3,
do not allow raw or reformatted data, samples included, to be passed on; see
docs/PROJECT.md, decision log):

    slice.bin.gz   the first N minutes of one DEV day, every event, lossless
                   (container: cpp/include/mmsim/evt_slice.hpp)
    signal.bin.gz  the matching records of a .sig file (SPEC §3.2)
    manifest.json  provenance and hashes; type SliceManifest in site/src/sim/types.ts

The slice holds exactly the events that `mmsim <evt> --minutes N` reads, so native and
browser runs are comparable. The signal comes from a walk-forward dev run, and the export
fails unless its fold has max(train) < validation < this day and the model hash matches.
"""

from __future__ import annotations

import argparse
import dataclasses
import gzip
import hashlib
import json
from pathlib import Path

import numpy as np

from mmml.data.evt import read_evt
from mmml.ml.sigio import _model_sha256, read_sig_any

MANIFEST_VERSION = 1
MAGIC = b"MMSLC001"
DEV_DAYS = (20241201, 20250101, 20250201, 20250301)  # SPEC §7.1: never test days
DEFAULT_SIGNAL_RUN = "results/dev_runs/20261214T193115Z_dev-lgbm-1s"


def _leb128(x: np.ndarray) -> bytes:
    """Zigzag LEB128 of a signed integer column."""
    x = x.astype(np.int64)
    u = ((x << 1) ^ (x >> 63)).astype(np.uint64)
    n = np.ones(len(u), np.int64)
    for k in range(1, 10):
        n += u >= np.uint64(1 << (7 * k))
    pos = np.arange(10)[None, :]
    cols = np.stack([(u >> np.uint64(7 * k)) & np.uint64(0x7F) for k in range(10)], axis=1).astype(np.uint8)
    cols[pos < n[:, None] - 1] |= 0x80
    return cols[pos < n[:, None]].tobytes()


def encode_slice(header: bytes, ev: np.ndarray) -> bytes:
    """header: packed 64-byte .evt header with n_events == len(ev)."""
    if (ev["reserved"] != 0).any() or (ev["flags"] > 3).any() or (ev["side"] > 1).any() or (ev["type"] > 1).any():
        raise ValueError("event bytes outside the .evt v1 range")
    ts, px = ev["local_ts_us"].astype(np.int64), ev["price_ticks"].astype(np.int64)
    cols = [
        _leb128(np.diff(ts, prepend=0)),
        _leb128(ts - ev["exch_ts_us"].astype(np.int64)),
        _leb128(ev["qty_lots"]),
        _leb128(np.diff(px, prepend=0)),
        (ev["type"] | ev["side"] << 1 | ev["flags"] << 2).astype(np.uint8).tobytes(),
    ]
    return MAGIC + header + np.array([len(c) for c in cols], "<u4").tobytes() + b"".join(cols)


def _gz(b: bytes) -> bytes:
    return gzip.compress(b, 9, mtime=0)


def _signal(run: Path, symbol: str, day: int, t_end: int) -> tuple[bytes, dict]:
    fold = json.loads((run / "folds" / f"{symbol}_{day}.json").read_text())
    if not (max(fold["train_dates"]) < fold["val_date"] < day == fold["test_date"]):
        raise ValueError("the signal's model saw this day (or a later one)")
    model = run / "models" / f"{symbol}_{day}.txt"
    sha = _model_sha256(model)
    if sha != fold["model_sha256"]:
        raise ValueError("model file does not match its fold record")
    src = run / "sig" / symbol / f"fold_{day}" / f"{symbol}_{day}.test.sig"
    meta, rec = read_sig_any(src)
    if meta.date != day or meta.symbol != symbol:
        raise ValueError("signal header is for another day or symbol")
    raw = src.read_bytes()
    n = int(np.searchsorted(rec["ts_us"], t_end, side="right"))
    # v1 image: the 32 header bytes (no record count) and the first n 16-byte records
    body = raw[len(raw) - 16 * len(rec) :][: 16 * n]
    head = raw[:8] + (1).to_bytes(4, "little") + raw[12:32]
    return head + body, {
        "run_id": fold["run_id"],
        "train_dates": fold["train_dates"],
        "val_date": fold["val_date"],
        "model_sha256": sha,
        "horizon_us": json.loads((run / "config.json").read_text())["horizon_us"],
        "n_records": n,
        "first_ts_us": int(rec["ts_us"][0]),
    }


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--evt", type=Path, default=Path("data/bin/BTCUSDT_20250301.evt"))
    ap.add_argument("--minutes", type=int, default=16)
    ap.add_argument("--warmup-min", type=int, default=5)
    ap.add_argument("--signal-run", type=Path, default=Path(DEFAULT_SIGNAL_RUN))
    ap.add_argument("--no-signal", action="store_true")
    ap.add_argument("--out", type=Path, default=Path("site/public/sim"))
    a = ap.parse_args(argv)

    hdr, full = read_evt(a.evt)
    if hdr.date not in DEV_DAYS:
        raise SystemExit(f"{hdr.date} is not a dev day; test days must never be exported")
    t_end = int(full["local_ts_us"][0]) + a.minutes * 60_000_000
    ev = np.array(full[: int(np.searchsorted(full["local_ts_us"], t_end, side="right"))])
    hdr = dataclasses.replace(hdr, n_events=len(ev))

    a.out.mkdir(parents=True, exist_ok=True)
    blob = _gz(encode_slice(hdr.pack(), ev))
    (a.out / "slice.bin.gz").write_bytes(blob)
    manifest = {
        "version": MANIFEST_VERSION,
        "symbol": hdr.symbol,
        "date": hdr.date,
        "tick_size": hdr.tick_size,
        "lot_size": hdr.lot_size,
        "minutes": a.minutes,
        "warmup_min": a.warmup_min,
        "n_events": len(ev),
        "events_sha256": hashlib.sha256(ev.tobytes()).hexdigest(),
        "slice_bytes": len(blob),
        "signal": None,
    }
    (a.out / "signal.bin.gz").unlink(missing_ok=True)
    if not a.no_signal:
        sig, info = _signal(a.signal_run, hdr.symbol, hdr.date, int(ev["local_ts_us"][-1]))
        (a.out / "signal.bin.gz").write_bytes(_gz(sig))
        manifest["signal"] = info
    (a.out / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    print(f"{hdr.symbol} {hdr.date}: {len(ev)} events, {len(blob) / 1e6:.2f} MB gz, signal={'yes' if manifest['signal'] else 'no'}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
