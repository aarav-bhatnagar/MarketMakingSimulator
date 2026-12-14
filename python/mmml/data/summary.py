"""Data summary table for the converted ``.evt`` files (M1 acceptance).

Counts are recomputed from the ``.evt`` files themselves (streamed in blocks); source
statistics (sortedness, feed latency, grid checks) come from the converter's
``.stats.json`` sidecars. Writes ``results/summary/data_summary.md`` and ``.csv``.

CLI::

    set PYTHONPATH=python
    .venv\\Scripts\\python -m mmml.data.summary [--bin-dir data/bin] [--out-dir results/summary]
"""

from __future__ import annotations

import argparse
import csv
import json
import sys
from datetime import datetime, timezone
from pathlib import Path

import numpy as np

from .convert import DEFAULT_OUT_DIR as DEFAULT_BIN_DIR
from .convert import stats_path
from .download import REPO_ROOT
from .evt import FLAG_BATCH_LAST, FLAG_SNAPSHOT, TYPE_BOOK, TYPE_TRADE, read_evt

DEFAULT_SUMMARY_DIR = REPO_ROOT / "results" / "summary"
BLOCK = 1 << 22

COLUMNS = [
    "symbol", "date", "n_events", "n_book", "n_trades", "n_snapshot_rows", "snapshot_blocks", "n_batches",
    "first_local_utc", "last_local_utc", "span_h", "max_gap_s", "max_gap_end_utc", "book_src_inversions", "trade_src_inversions",
    "latency_p50_ms", "latency_p99_ms", "latency_max_ms", "latency_negative_rows", "tick_size", "lot_size",
    "price_grid_gcd", "qty_grid_gcd", "evt_MB", "raw_book_MB", "raw_trades_MB",
]


def _utc(ts_us: int) -> str:
    return datetime.fromtimestamp(ts_us / 1e6, tz=timezone.utc).strftime("%Y-%m-%d %H:%M:%S.%f")[:-3]


def scan_evt(path: Path) -> dict:
    """Stream an .evt file and recount everything the summary reports; checks sort order."""
    hdr, ev = read_evt(path, mmap=True)
    n_book = n_trades = n_snap = snap_blocks = n_batches = 0
    prev_ts = None
    prev_book_snap = False
    max_gap, max_gap_at = 0, 0
    for s in range(0, hdr.n_events, BLOCK):
        blk = np.asarray(ev[s:s + BLOCK])
        ts, ty, fl = blk["local_ts_us"], blk["type"], blk["flags"]
        if prev_ts is not None and ts[0] < prev_ts or (np.diff(ts) < 0).any():
            raise ValueError(f"{path}: local_ts not sorted near event {s}")
        if not np.isin(ty, (TYPE_BOOK, TYPE_TRADE)).all():
            raise ValueError(f"{path}: unknown event type near event {s}")
        d = np.diff(ts, prepend=ts[0] if prev_ts is None else prev_ts)
        k = int(np.argmax(d))
        if d[k] > max_gap:
            max_gap, max_gap_at = int(d[k]), int(ts[k])
        prev_ts = int(ts[-1])
        book = ty == TYPE_BOOK
        n_book += int(book.sum())
        n_trades += int((~book).sum())
        snap = (fl[book] & FLAG_SNAPSHOT) != 0
        n_snap += int(snap.sum())
        if len(snap):
            prev = np.concatenate(([prev_book_snap], snap[:-1]))
            snap_blocks += int((snap & ~prev).sum())
            prev_book_snap = bool(snap[-1])
        n_batches += int(((fl & FLAG_BATCH_LAST) != 0).sum())
    first = int(ev[0]["local_ts_us"]) if hdr.n_events else 0
    last = int(ev[-1]["local_ts_us"]) if hdr.n_events else 0
    del ev
    return {"header": hdr, "n_book": n_book, "n_trades": n_trades, "n_snapshot_rows": n_snap,
            "snapshot_blocks": snap_blocks, "n_batches": n_batches, "first": first, "last": last,
            "max_gap_us": max_gap, "max_gap_end": max_gap_at}


def summarize(bin_dir: Path = DEFAULT_BIN_DIR, out_dir: Path = DEFAULT_SUMMARY_DIR) -> list[dict]:
    rows = []
    files = sorted(Path(bin_dir).glob("*.evt"))
    if not files:
        raise FileNotFoundError(f"no .evt files in {bin_dir}")
    for f in files:
        sc = scan_evt(f)
        h = sc["header"]
        sp = stats_path(f)
        st = json.loads(sp.read_text()) if sp.exists() else None
        if st is not None:
            for k in ("n_book", "n_trades"):
                if st[k] != sc[k]:
                    raise ValueError(f"{f}: {k} in .evt ({sc[k]}) != converter stats ({st[k]})")
        lat = (st or {}).get("feed_latency_sampled_us", {})
        b, t = (st or {}).get("book", {}), (st or {}).get("trades", {})
        lat_max = max(b.get("latency_max_us", 0), t.get("latency_max_us", 0)) if st else None
        rows.append({
            "symbol": h.symbol, "date": f"{h.date // 10000:04d}-{h.date // 100 % 100:02d}-{h.date % 100:02d}",
            "n_events": h.n_events, "n_book": sc["n_book"], "n_trades": sc["n_trades"],
            "n_snapshot_rows": sc["n_snapshot_rows"], "snapshot_blocks": sc["snapshot_blocks"],
            "n_batches": sc["n_batches"],
            "first_local_utc": _utc(sc["first"]), "last_local_utc": _utc(sc["last"]),
            "span_h": round((sc["last"] - sc["first"]) / 3.6e9, 3),
            "max_gap_s": round(sc["max_gap_us"] / 1e6, 3), "max_gap_end_utc": _utc(sc["max_gap_end"]),
            "book_src_inversions": b.get("local_inversions"), "trade_src_inversions": t.get("local_inversions"),
            "latency_p50_ms": round(lat["p50"] / 1e3, 3) if lat else None,
            "latency_p99_ms": round(lat["p99"] / 1e3, 3) if lat else None,
            "latency_max_ms": round(lat_max / 1e3, 1) if lat_max is not None else None,
            "latency_negative_rows": (b.get("latency_negative_rows", 0) + t.get("latency_negative_rows", 0))
            if st else None,
            "tick_size": h.tick_size, "lot_size": h.lot_size,
            "price_grid_gcd": int(np.gcd(b["price_tick_gcd"], t["price_tick_gcd"])) if st else None,
            "qty_grid_gcd": int(np.gcd(b["qty_lot_gcd"], t["qty_lot_gcd"])) if st else None,
            "evt_MB": round(f.stat().st_size / 1e6, 1),
            "raw_book_MB": round(Path(b["path"]).stat().st_size / 1e6, 1) if b and Path(b["path"]).exists() else None,
            "raw_trades_MB": round(Path(t["path"]).stat().st_size / 1e6, 1) if t and Path(t["path"]).exists() else None,
        })
        print(f"{f.name}: {h.n_events:,} events", flush=True)

    out_dir = Path(out_dir)
    out_dir.mkdir(parents=True, exist_ok=True)
    with open(out_dir / "data_summary.csv", "w", newline="") as fh:
        w = csv.DictWriter(fh, fieldnames=COLUMNS)
        w.writeheader()
        w.writerows(rows)
    (out_dir / "data_summary.md").write_text(render_markdown(rows), encoding="utf-8")
    return rows


def _totals(rows: list[dict], key: str) -> int:
    return sum(r[key] for r in rows if r[key] is not None)


def render_markdown(rows: list[dict]) -> str:
    show = ["symbol", "date", "n_events", "n_book", "n_trades", "n_snapshot_rows", "snapshot_blocks",
            "first_local_utc", "last_local_utc", "max_gap_s", "book_src_inversions", "trade_src_inversions",
            "latency_p50_ms", "latency_p99_ms", "latency_max_ms", "evt_MB"]

    def fmt(v):
        return f"{v:,}" if isinstance(v, int) and not isinstance(v, bool) else ("" if v is None else str(v))

    lines = [
        "# Data summary (M1)",
        "",
        "Binance USDT-M perpetuals, Tardis.dev free samples (1st of each month), converted to `.evt` "
        "(SPEC.md 3.1). Generated by `python -m mmml.data.summary`; counts are recomputed from the `.evt` files.",
        "",
        "Columns: `*_src_inversions` = rows whose `local_timestamp` is smaller than the previous row's in the "
        "source CSV; latency = `local_ts - exch_ts` (p50/p99 sampled over the day, max exact); "
        "`snapshot_blocks` = runs of `is_snapshot=true` book rows (blocks after the first are mid-day book resets); "
        "`max_gap_s` = largest gap between consecutive events (local time).",
        "",
        "| " + " | ".join(show) + " |",
        "|" + "|".join("---" if c in ("symbol", "date", "first_local_utc", "last_local_utc") else "---:"
                       for c in show) + "|",
    ]
    for r in rows:
        lines.append("| " + " | ".join(fmt(r[c]) for c in show) + " |")
    lines += ["", "## Totals", "", "| scope | files | n_events | n_book | n_trades | n_snapshot_rows | evt_MB |",
              "|---|---:|---:|---:|---:|---:|---:|"]
    for scope in sorted({r["symbol"] for r in rows}) + ["ALL"]:
        sub = rows if scope == "ALL" else [r for r in rows if r["symbol"] == scope]
        lines.append(f"| {scope} | {len(sub)} | {_totals(sub, 'n_events'):,} | {_totals(sub, 'n_book'):,} | "
                     f"{_totals(sub, 'n_trades'):,} | {_totals(sub, 'n_snapshot_rows'):,} | "
                     f"{sum(r['evt_MB'] for r in sub):,.1f} |")
    lines += ["", "## Tick / lot sizes", "",
              "Every price and amount was checked to be an exact multiple of the tick / lot (|x/step - round| < 1e-6). "
              "`gcd` is the gcd of all integer ticks (lots) in the symbol's files: 1 means the grid is not coarser.", "",
              "| symbol | tick_size | lot_size | price gcd (ticks) | qty gcd (lots) |", "|---|---:|---:|---:|---:|"]
    for sym in sorted({r["symbol"] for r in rows}):
        sub = [r for r in rows if r["symbol"] == sym]
        ts_ = sorted({r["tick_size"] for r in sub})
        ls_ = sorted({r["lot_size"] for r in sub})
        pg = [r["price_grid_gcd"] for r in sub if r["price_grid_gcd"] is not None]
        qg = [r["qty_grid_gcd"] for r in sub if r["qty_grid_gcd"] is not None]
        pg_s = str(int(np.gcd.reduce(pg))) if pg else "n/a"
        qg_s = str(int(np.gcd.reduce(qg))) if qg else "n/a"
        lines.append(f"| {sym} | {'/'.join(f'{x:g}' for x in ts_)} | {'/'.join(f'{x:g}' for x in ls_)} | "
                     f"{pg_s} | {qg_s} |")
    lines.append("")
    return "\n".join(lines)


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description="Write results/summary/data_summary.{md,csv}.")
    ap.add_argument("--bin-dir", type=Path, default=DEFAULT_BIN_DIR)
    ap.add_argument("--out-dir", type=Path, default=DEFAULT_SUMMARY_DIR)
    args = ap.parse_args(argv)
    rows = summarize(args.bin_dir, args.out_dir)
    print(f"{len(rows)} files, {_totals(rows, 'n_events'):,} events -> {args.out_dir}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
