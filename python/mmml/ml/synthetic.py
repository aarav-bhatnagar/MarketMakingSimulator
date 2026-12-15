"""SYNTHETIC feature files that follow the featdump contract exactly (for tests and dry
runs before the real M6 files exist). Never use these for reported results.

The planted signal: per grid step the log-mid moves by ``beta * obi_1[t] + sigma * eps``,
with ``obi_1`` an AR(1) process. The forward h-return is therefore a known function of
``obi_1`` (plus noise); every other feature column is independent noise.
"""

from __future__ import annotations

import json
import zlib
from datetime import datetime, timezone
from pathlib import Path

import numpy as np

from .featio import CONTRACT_COLUMNS


def _day_start_us(date: int) -> int:
    d = datetime.strptime(str(date), "%Y%m%d").replace(tzinfo=timezone.utc)
    return int(d.timestamp()) * 1_000_000


def make_day(symbol: str, date: int, n_rows: int = 6000, grid_ms: int = 100, warmup_rows: int = 300,
             beta: float = 2e-5, sigma: float = 1e-4, phi: float = 0.95, invalid_frac: float = 0.01,
             seed: int = 0, gaps_rows: tuple[tuple[int, int], ...] = ()) -> tuple[np.ndarray, dict]:
    rng = np.random.default_rng([seed, date, zlib.crc32(symbol.encode())])
    grid_us = grid_ms * 1000
    ts = _day_start_us(date) + np.arange(n_rows, dtype=np.int64) * grid_us
    obi = np.empty(n_rows)
    obi[0] = 0.0
    e = rng.standard_normal(n_rows) * 0.3
    for t in range(1, n_rows):
        obi[t] = phi * obi[t - 1] + e[t]
    dlog = np.zeros(n_rows)
    dlog[1:] = beta * obi[:-1] + sigma * rng.standard_normal(n_rows - 1)
    mid = 100.0 * np.exp(np.cumsum(dlog))
    valid = np.ones(n_rows)
    n_bad = int(invalid_frac * n_rows)
    if n_bad:
        valid[rng.choice(n_rows, n_bad, replace=False)] = 0.0
    gaps = []
    for a, b in gaps_rows:  # reconnect gap between rows a and b: no samples strictly inside
        valid[a + 1:b] = 0.0
        gaps.append([int(ts[a]), int(ts[b])])
    cols = {c: rng.standard_normal(n_rows) for c in CONTRACT_COLUMNS}
    cols["ts_us"] = ts.astype(np.float64)
    cols["mid"] = np.where(valid != 0, mid, np.nan)
    cols["valid"] = valid
    cols["obi_1"] = obi
    sec = (ts // 1_000_000) % 86400
    cols["tod_sin"] = np.sin(2 * np.pi * sec / 86400)
    cols["tod_cos"] = np.cos(2 * np.pi * sec / 86400)
    for c in CONTRACT_COLUMNS[3:]:
        cols[c] = np.where(valid != 0, cols[c], np.nan)
    arr = np.column_stack([cols[c] for c in CONTRACT_COLUMNS]).astype("<f8")
    meta = {"symbol": symbol, "date": int(date), "tick_size": 0.1, "lot_size": 0.001, "grid_ms": grid_ms,
            "n_samples": int(n_rows), "columns": list(CONTRACT_COLUMNS),
            "warmup_end_ts_us": int(ts[min(warmup_rows, n_rows - 1)]), "featdump_version": "synthetic-0",
            "gaps_us": gaps}
    return arr, meta


def write_day(out_dir: Path, arr: np.ndarray, meta: dict) -> Path:
    out_dir = Path(out_dir)
    out_dir.mkdir(parents=True, exist_ok=True)
    p = out_dir / f"{meta['symbol']}_{meta['date']}.npy"
    np.save(p, arr)
    p.with_suffix(".json").write_text(json.dumps(meta, indent=1))
    return p


def synthetic_dates(n: int) -> list[int]:
    """First days of n months from 2024-12: the study's dev days, then later months."""
    return [int(f"{2024 + (m + 11) // 12}{(m + 11) % 12 + 1:02d}01") for m in range(n)]


def write_synthetic_set(out_dir: Path, symbols=("BTCUSDT", "ETHUSDT"), n_days: int = 12, **kw) -> list[Path]:
    return [write_day(out_dir, *make_day(s, d, **kw)) for s in symbols for d in synthetic_dates(n_days)]
