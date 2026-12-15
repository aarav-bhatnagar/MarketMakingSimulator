"""Reader for featdump output (the feature-file contract).

``{SYM}_{YYYYMMDD}.npy``: ``<f8`` 2-D array (n_samples, n_cols).
``{SYM}_{YYYYMMDD}.json``: {"symbol", "date", "tick_size", "lot_size", "grid_ms", "n_samples",
"columns", "warmup_end_ts_us", "featdump_version", "gaps_us": [[start_us, end_us], ...]}; see
SPEC 6.1. ``gaps_us`` is required (empty on a day without gaps): without it, labels that span
a reconnect gap could not be dropped.

Columns are always looked up by NAME from the sidecar, never by position.
"""

from __future__ import annotations

import json
import re
from dataclasses import dataclass
from pathlib import Path

import numpy as np

# Non-feature columns of the contract.
TS_COL, MID_COL, VALID_COL = "ts_us", "mid", "valid"
META_COLS = (TS_COL, MID_COL, VALID_COL)

# Model features in the contract order (ts_us, mid and valid are never model inputs).
FULL_FEATURES: tuple[str, ...] = (
    "obi_1", "obi_3", "obi_5", "obi_10", "microprice_minus_mid_ticks", "spread_ticks",
    "ofi_100ms", "ofi_1s", "ofi_5s", "tfi_1s", "tfi_5s", "tfi_30s",
    "trade_count_1s", "trade_vol_1s", "trade_count_5s", "trade_vol_5s",
    "rv_ewma", "ret_1s", "ret_5s", "ret_30s", "tod_sin", "tod_cos",
)
CONTRACT_COLUMNS: tuple[str, ...] = META_COLS + FULL_FEATURES

FEATURE_SETS: dict[str, tuple[str, ...]] = {
    "full": FULL_FEATURES,
    "obi": ("obi_1", "obi_3", "obi_5", "obi_10"),
}

REQUIRED_META_KEYS = ("symbol", "date", "tick_size", "lot_size", "grid_ms", "n_samples", "columns",
                      "warmup_end_ts_us", "featdump_version", "gaps_us")

_NAME_RE = re.compile(r"^([A-Z0-9]+)_(\d{8})\.npy$")


@dataclass
class FeatureDay:
    path: Path
    meta: dict
    data: np.ndarray  # (n_samples, n_cols) float64, read-only memmap

    @property
    def symbol(self) -> str:
        return self.meta["symbol"]

    @property
    def date(self) -> int:
        return int(self.meta["date"])

    @property
    def grid_us(self) -> int:
        return int(round(float(self.meta["grid_ms"]) * 1000))

    @property
    def warmup_end_ts_us(self) -> int:
        return int(self.meta["warmup_end_ts_us"])

    def col(self, name: str) -> np.ndarray:
        try:
            j = self.meta["columns"].index(name)
        except ValueError:
            raise KeyError(f"{self.path.name}: no column {name!r}") from None
        return self.data[:, j]

    @property
    def gaps(self) -> np.ndarray:
        """(k, 2) int64 [start_us, end_us] reconnect gaps."""
        return np.asarray(self.meta["gaps_us"], dtype=np.int64).reshape(-1, 2)

    @property
    def ts_us(self) -> np.ndarray:
        return self.col(TS_COL).astype(np.int64)

    def matrix(self, names: tuple[str, ...] | list[str], rows: np.ndarray | None = None) -> np.ndarray:
        """Feature matrix (float32, C-order) with the given columns in the given order."""
        idx = [self.meta["columns"].index(n) if n in self.meta["columns"] else -1 for n in names]
        missing = [n for n, j in zip(names, idx) if j < 0]
        if missing:
            raise KeyError(f"{self.path.name}: missing feature columns {missing}")
        src = self.data if rows is None else self.data[rows]
        return np.ascontiguousarray(src[:, idx], dtype=np.float32)


def feature_path(feature_dir: Path, symbol: str, date: int) -> Path:
    return Path(feature_dir) / f"{symbol}_{date}.npy"


def discover_dates(feature_dir: Path, symbol: str) -> list[int]:
    """Sorted dates for which ``{symbol}_{date}.npy`` and its ``.json`` both exist."""
    out = []
    for p in Path(feature_dir).glob(f"{symbol}_*.npy"):
        m = _NAME_RE.match(p.name)
        if m and m.group(1) == symbol and p.with_suffix(".json").exists():
            out.append(int(m.group(2)))
    return sorted(out)


def load_day(path: Path, mmap: bool = True) -> FeatureDay:
    path = Path(path)
    meta = json.loads(path.with_suffix(".json").read_text())
    missing = [k for k in REQUIRED_META_KEYS if k not in meta]
    if missing:
        raise ValueError(f"{path.name}: sidecar missing keys {missing}")
    data = np.load(path, mmap_mode="r" if mmap else None)
    if data.dtype != np.dtype("<f8") or data.ndim != 2:
        raise ValueError(f"{path.name}: expected 2-D <f8, got {data.dtype} {data.shape}")
    cols = meta["columns"]
    if len(cols) != data.shape[1] or len(set(cols)) != len(cols):
        raise ValueError(f"{path.name}: {len(cols)} column names for {data.shape[1]} columns (or duplicates)")
    if data.shape[0] != int(meta["n_samples"]):
        raise ValueError(f"{path.name}: n_samples {meta['n_samples']} != rows {data.shape[0]}")
    for c in META_COLS:
        if c not in cols:
            raise ValueError(f"{path.name}: missing required column {c!r}")
    day = FeatureDay(path, meta, data)
    ts = day.ts_us
    if len(ts) > 1 and np.any(np.diff(ts) <= 0):
        raise ValueError(f"{path.name}: ts_us must be strictly increasing")
    g = day.gaps
    if len(g) and np.any(g[:, 1] < g[:, 0]):
        raise ValueError(f"{path.name}: gap with end < start")
    stem = _NAME_RE.match(path.name)
    if stem and (stem.group(1) != meta["symbol"] or int(stem.group(2)) != int(meta["date"])):
        raise ValueError(f"{path.name}: file name disagrees with sidecar symbol/date")
    return day
