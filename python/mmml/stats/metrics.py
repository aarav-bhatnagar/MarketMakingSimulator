"""Point metrics for strategy evaluation (SPEC §8).

All PnL inputs are *per-day lists* of 1-minute mark-to-mid equity changes in USDT,
net of fees: ``days[d][t] = equity(t+1 min) - equity(t)`` on test day ``d``,
restricted to the scored window (the 30-min warm-up is excluded upstream).
A single 1-D array is also accepted and treated as one day.

Fill / inventory helpers take plain numpy arrays so they can be fed directly from
``mmsim`` fill logs without coupling this module to a file format.

Conventions
-----------
* ``side``: +1 = we bought (our bid was hit), -1 = we sold (our ask was lifted).
* Timestamps: integers in one unit (ns recommended); ``horizon`` uses the same unit.
* Sharpe uses the sample standard deviation (``ddof=1``) and the 365-day
  annualisation ``sqrt(525600)`` for 1-minute data.
"""

from __future__ import annotations

from collections.abc import Sequence
from dataclasses import dataclass

import numpy as np

MINUTES_PER_YEAR = 525_600
NS_PER_SECOND = 1_000_000_000

DaysLike = Sequence[np.ndarray] | np.ndarray


def as_day_list(days: DaysLike) -> list[np.ndarray]:
    """Normalise input to a list of finite, non-empty float64 1-D arrays (one per day)."""
    if isinstance(days, np.ndarray) and days.ndim == 1:
        days = [days]
    out = [np.asarray(d, dtype=np.float64).ravel() for d in days]
    if not out:
        raise ValueError("no days given")
    for i, d in enumerate(out):
        if d.size == 0:
            raise ValueError(f"day {i} is empty")
        if not np.all(np.isfinite(d)):
            raise ValueError(f"day {i} contains non-finite values")
    return out


def concat_days(days: DaysLike) -> np.ndarray:
    """Concatenate the per-day series in day order (the series Sharpe is computed on)."""
    return np.concatenate(as_day_list(days))


def split_by_day(x: np.ndarray, day_ids: np.ndarray) -> list[np.ndarray]:
    """Split a flat series into per-day arrays using a parallel array of day ids.

    ``day_ids`` must be non-decreasing (days in chronological order, contiguous).
    """
    x = np.asarray(x, dtype=np.float64).ravel()
    day_ids = np.asarray(day_ids).ravel()
    if x.shape != day_ids.shape:
        raise ValueError("x and day_ids must have the same length")
    if day_ids.size and np.any(day_ids[1:] < day_ids[:-1]):
        raise ValueError("day_ids must be non-decreasing (contiguous days)")
    cuts = np.flatnonzero(day_ids[1:] != day_ids[:-1]) + 1
    return np.split(x, cuts)


def equity_to_changes(equity: np.ndarray, start_equity: float | None = None) -> np.ndarray:
    """1-min equity samples of one day -> equity changes.

    If ``start_equity`` is given, the first change is ``equity[0] - start_equity``
    (length preserved); otherwise ``np.diff(equity)`` (length - 1).
    """
    e = np.asarray(equity, dtype=np.float64).ravel()
    if start_equity is None:
        return np.diff(e)
    return np.diff(e, prepend=start_equity)


def sharpe(days: DaysLike, periods_per_year: float = MINUTES_PER_YEAR, ddof: int = 1) -> float:
    """Annualised Sharpe ``mean/std * sqrt(periods_per_year)`` over the concatenated series.

    No risk-free rate is subtracted (returns are PnL changes of a market-neutral book).
    Returns NaN when the standard deviation is zero.
    """
    x = concat_days(days)
    if x.size <= ddof:
        raise ValueError("not enough observations")
    sd = x.std(ddof=ddof)
    if sd == 0.0:
        return float("nan")
    return float(x.mean() / sd * np.sqrt(periods_per_year))


@dataclass(frozen=True)
class PnLSummary:
    total: float
    per_day: np.ndarray  # total PnL of each day, USDT
    mean_per_day: float
    std_per_day: float  # ddof=1; NaN with a single day
    n_days: int
    n_obs: int


def pnl_summary(days: DaysLike) -> PnLSummary:
    """Total and per-day net PnL (USDT)."""
    dl = as_day_list(days)
    per_day = np.array([d.sum() for d in dl])
    return PnLSummary(
        total=float(per_day.sum()),
        per_day=per_day,
        mean_per_day=float(per_day.mean()),
        std_per_day=float(per_day.std(ddof=1)) if per_day.size > 1 else float("nan"),
        n_days=len(dl),
        n_obs=int(sum(d.size for d in dl)),
    )


@dataclass(frozen=True)
class Drawdown:
    max_drawdown: float  # >= 0, USDT
    peak_index: int  # index into the cumulative-equity path (0 = start, before any change)
    trough_index: int


def max_drawdown(days: DaysLike) -> Drawdown:
    """Maximum peak-to-trough decline of cumulative equity over the concatenated days.

    The equity path starts at 0 before the first change, so a loss on the very first
    minute counts. Indices refer to ``path = concatenate([[0], cumsum(x)])``.
    Days are chained (equity carries over), which matches the concatenated-series
    Sharpe; per-day drawdowns can be had by calling this on one day.
    """
    x = concat_days(days)
    path = np.concatenate([[0.0], np.cumsum(x)])
    running_peak = np.maximum.accumulate(path)
    dd = running_peak - path
    trough = int(np.argmax(dd))
    peak = int(np.argmax(path[: trough + 1])) if trough > 0 else 0
    return Drawdown(max_drawdown=float(dd[trough]), peak_index=peak, trough_index=trough)


@dataclass(frozen=True)
class InventoryStats:
    mean_abs: float  # mean |q| (time-weighted if dt is given)
    max_abs: float
    time_at_limit: float  # fraction of time with |q| >= q_max - tol


def inventory_stats(
    q: np.ndarray,
    q_max: float,
    dt: np.ndarray | None = None,
    tol: float = 1e-9,
) -> InventoryStats:
    """Inventory statistics.

    Parameters
    ----------
    q : inventory samples (lots or base units, signed).
    q_max : the hard limit ``|q| <= q_max`` of the strategy (same unit as q).
    dt : optional durations each sample was held (any time unit). When omitted the
        samples are assumed to be on a regular grid (equal weights).
    tol : |q| >= q_max - tol counts as "at limit" (guards float rounding).
    """
    q = np.abs(np.asarray(q, dtype=np.float64).ravel())
    if q.size == 0:
        raise ValueError("empty inventory series")
    w = np.ones_like(q) if dt is None else np.asarray(dt, dtype=np.float64).ravel()
    if w.shape != q.shape or np.any(w < 0) or w.sum() <= 0:
        raise ValueError("dt must be non-negative, same length as q, with positive sum")
    at_limit = q >= q_max - tol
    return InventoryStats(
        mean_abs=float(np.average(q, weights=w)),
        max_abs=float(q.max()),
        time_at_limit=float(w[at_limit].sum() / w.sum()),
    )


def maker_ratio(is_maker: np.ndarray, qty: np.ndarray | None = None) -> float:
    """Fraction of fills that were passive (maker). Volume-weighted if ``qty`` is given.

    Returns NaN with no fills.
    """
    m = np.asarray(is_maker, dtype=bool).ravel()
    if m.size == 0:
        return float("nan")
    if qty is None:
        return float(m.mean())
    w = np.abs(np.asarray(qty, dtype=np.float64).ravel())
    return float(w[m].sum() / w.sum())


def mid_asof(mid_ts: np.ndarray, mid_px: np.ndarray, t: np.ndarray) -> np.ndarray:
    """Last mid observed at or before each ``t`` (strictly backward-looking lookup).

    NaN where ``t`` precedes the first mid or lies after the last mid timestamp
    (the end of the data: the true mid there is unknown, e.g. after day end).
    ``mid_ts`` must be sorted ascending.
    """
    mid_ts = np.asarray(mid_ts)
    mid_px = np.asarray(mid_px, dtype=np.float64)
    t = np.asarray(t)
    pos = np.searchsorted(mid_ts, t, side="right") - 1
    valid = (pos >= 0) & (t <= mid_ts[-1])
    out = np.full(t.shape, np.nan)
    out[valid] = mid_px[pos[valid]]
    return out


def spread_captured(side: np.ndarray, fill_px: np.ndarray, mid_at_fill: np.ndarray) -> np.ndarray:
    """Per-fill half-spread captured vs the mid at fill time: ``side * (mid - px)``.

    Positive when we bought below / sold above the mid. Price units (multiply by qty
    for USDT).
    """
    side = np.asarray(side, dtype=np.float64)
    return side * (np.asarray(mid_at_fill, dtype=np.float64) - np.asarray(fill_px, dtype=np.float64))


@dataclass(frozen=True)
class AdverseSelection:
    mid_move: np.ndarray  # per fill: side * (mid(t+h) - mid(t)); negative = adverse
    markout: np.ndarray  # per fill: side * (mid(t+h) - fill_px); NaN if fill_px not given
    mean_mid_move: float  # over valid fills
    mean_markout: float
    n_valid: int  # fills with a known mid at t and t+h


def adverse_selection(
    fill_ts: np.ndarray,
    side: np.ndarray,
    mid_ts: np.ndarray,
    mid_px: np.ndarray,
    horizon: int = NS_PER_SECOND,
    fill_px: np.ndarray | None = None,
) -> AdverseSelection:
    """Adverse selection: signed mid move ``horizon`` after each fill (default 1 s in ns).

    ``mid_move = side * (mid(t + h) - mid(t))`` where ``mid(.)`` is the as-of mid
    (:func:`mid_asof`). For a maker, a negative mean means the market moved against
    us after we were filled. ``markout = side * (mid(t+h) - fill_px)`` additionally
    credits the captured half-spread. Fills whose ``t + h`` lies beyond the last mid
    sample (e.g. at day end) get NaN and are excluded from the means: no
    extrapolation past the data. Pass the mid series of a single day so a horizon
    never crosses into the next day.
    """
    fill_ts = np.asarray(fill_ts)
    side = np.asarray(side, dtype=np.float64)
    m0 = mid_asof(mid_ts, mid_px, fill_ts)
    m1 = mid_asof(mid_ts, mid_px, fill_ts + horizon)
    move = side * (m1 - m0)
    if fill_px is not None:
        mk = side * (m1 - np.asarray(fill_px, dtype=np.float64))
    else:
        mk = np.full(move.shape, np.nan)
    valid = np.isfinite(move)
    n_valid = int(valid.sum())
    return AdverseSelection(
        mid_move=move,
        markout=mk,
        mean_mid_move=float(move[valid].mean()) if n_valid else float("nan"),
        mean_markout=float(np.nanmean(mk[valid])) if n_valid and fill_px is not None else float("nan"),
        n_valid=n_valid,
    )


def sharpe_per_day(days: DaysLike, periods_per_year: float = MINUTES_PER_YEAR, ddof: int = 1) -> np.ndarray:
    """Annualised Sharpe of each day separately (NaN for a zero-variance day)."""
    return np.array([sharpe(d, periods_per_year, ddof) for d in as_day_list(days)])
