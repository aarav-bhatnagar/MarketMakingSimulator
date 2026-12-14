"""Labels: forward mid log-return at horizon h (SPEC 6.2, 7).

``y[T] = log(mid[T + h]) - log(mid[T])`` using only the ``mid`` column of one day's feature
file. A row gets no label (it is dropped) when any of these holds:

* ``T + h`` is past the last row of the day (the horizon crosses the end of the day),
* there is no row exactly at ``T + h`` (hole in the grid),
* ``valid == 0`` at ``T`` or at ``T + h``,
* ``(T, T + h]`` intersects a reconnect gap ``[start_us, end_us]`` from the sidecar
  (A1-S5; gaps are treated as closed intervals),
* ``T < warmup_end_ts_us`` (warm-up period, not used for training or scoring),
* ``mid`` is not finite and positive at ``T`` or ``T + h``.

The label is computed per day, so it can never use data from another day.
"""

from __future__ import annotations

import re
from dataclasses import dataclass

import numpy as np

from .featio import FeatureDay

_H_RE = re.compile(r"^\s*(\d+)\s*(us|ms|s|m)\s*$")
_UNIT_US = {"us": 1, "ms": 1_000, "s": 1_000_000, "m": 60_000_000}


def parse_horizon(h: str | int) -> int:
    """'1s' / '5s' / '500ms' / int microseconds -> microseconds."""
    if isinstance(h, (int, np.integer)):
        us = int(h)
    else:
        m = _H_RE.match(h)
        if not m:
            raise ValueError(f"bad duration {h!r} (use e.g. 1s, 5s, 500ms)")
        us = int(m.group(1)) * _UNIT_US[m.group(2)]
    if us < 0:
        raise ValueError("duration must be non-negative")
    return us


def horizon_name(us: int) -> str:
    return f"{us // 1_000_000}s" if us % 1_000_000 == 0 else f"{us // 1000}ms" if us % 1000 == 0 else f"{us}us"


@dataclass
class Labels:
    rows: np.ndarray  # int64 row indices T with a label
    target_rows: np.ndarray  # int64 row indices of T + h
    y: np.ndarray  # float64 forward log-return


def gap_overlap(t0: np.ndarray, t1: np.ndarray, gaps: np.ndarray) -> np.ndarray:
    """True where the half-open window (t0, t1] intersects any closed gap [s, e]."""
    hit = np.zeros(len(t0), dtype=bool)
    for s, e in np.asarray(gaps, dtype=np.int64).reshape(-1, 2):
        hit |= (s <= t1) & (e > t0)
    return hit


def forward_log_return(ts_us: np.ndarray, mid: np.ndarray, valid: np.ndarray, horizon_us: int,
                       warmup_end_ts_us: int, gaps: np.ndarray | None = None) -> Labels:
    if horizon_us <= 0:
        raise ValueError("horizon must be positive")
    ts_us = np.asarray(ts_us, dtype=np.int64)
    mid = np.asarray(mid, dtype=np.float64)
    valid = np.asarray(valid)
    n = len(ts_us)
    if not (len(mid) == len(valid) == n):
        raise ValueError("ts_us, mid and valid must have equal length")
    if n == 0:
        e = np.zeros(0, np.int64)
        return Labels(e, e, np.zeros(0))
    target_ts = ts_us + int(horizon_us)
    j = np.searchsorted(ts_us, target_ts, side="left")
    jc = np.minimum(j, n - 1)
    exact = (j < n) & (ts_us[jc] == target_ts)
    ok_mid = np.isfinite(mid) & (mid > 0)
    ok_valid = valid != 0
    keep = exact & ok_valid & ok_valid[jc] & ok_mid & ok_mid[jc] & (ts_us >= int(warmup_end_ts_us))
    if gaps is not None and len(gaps):
        keep &= ~gap_overlap(ts_us, target_ts, gaps)
    rows = np.flatnonzero(keep).astype(np.int64)
    tgt = jc[rows].astype(np.int64)
    y = np.log(mid[tgt]) - np.log(mid[rows])
    return Labels(rows, tgt, y)


def day_labels(day: FeatureDay, horizon_us: int) -> Labels:
    if horizon_us % day.grid_us:
        raise ValueError(f"{day.path.name}: horizon {horizon_us} us is not a multiple of grid {day.grid_us} us")
    return forward_log_return(day.ts_us, day.col("mid"), day.col("valid"), horizon_us, day.warmup_end_ts_us,
                              day.gaps)


def tradable_return(day: FeatureDay, lab: Labels, latency_us: int) -> np.ndarray:
    """Return from the first grid row at or after ``T + latency`` to ``T + h``, aligned with
    ``lab`` (NaN where unavailable). This is the part of the label a quote placed after the
    model latency can still earn (A1-S6).

    The feature grid only knows the mid at grid times, so the start is rounded *up* to the
    next grid row (with a 1 ms latency on a 100 ms grid the first 100 ms are excluded).
    That is conservative: it removes at least the latency window, never less.
    """
    ts, mid, valid = day.ts_us, day.col("mid"), day.col("valid")
    t_start = ts[lab.rows] + int(latency_us)
    k = np.searchsorted(ts, t_start, side="left")
    kc = np.minimum(k, len(ts) - 1)
    ok = (k < len(ts)) & (kc < lab.target_rows) & (valid[kc] != 0) & np.isfinite(mid[kc]) & (mid[kc] > 0)
    if latency_us == 0:
        ok = np.ones(len(lab.rows), bool)
        kc = lab.rows
    out = np.full(len(lab.rows), np.nan)
    out[ok] = np.log(mid[lab.target_rows[ok]]) - np.log(mid[kc[ok]])
    return out
