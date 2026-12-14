"""Mandatory day-level check on daily ΔPnL (SPEC §8): Wilcoxon signed-rank + day-cluster bootstrap.

With only ~8 test dates the minute-level bootstrap leans on asymptotics; this check uses
the date as the unit and makes no assumption about intraday dependence.

Unit = calendar date. With several symbols, a date's value is the mean ΔPnL per
symbol-day on that date (BTC and ETH on one date are not independent, so they are never
treated as separate units). The cluster bootstrap resamples dates with replacement and
recomputes mean ΔPnL per symbol-day (ratio of sums, so dates with fewer symbols weigh
less). A Student-t interval on the per-date values is reported for reference: at n ≈ 8
the percentile cluster bootstrap is known to under-cover (it is the plug-in variance with
normal-ish quantiles); see the measured coverage in NOTES.md.
"""

from __future__ import annotations

from dataclasses import dataclass

import numpy as np
from scipy import stats as sps

from .bootstrap import DEFAULT_RESAMPLES, SeedLike, _rng
from .panel import PanelInput, check_same_structure, to_panel


@dataclass(frozen=True)
class DayLevel:
    dates: list
    delta_per_date: np.ndarray  # mean ΔPnL per symbol-day on each date (USDT)
    mean_delta: float  # mean ΔPnL per symbol-day over all dates
    wilcoxon_statistic: float
    wilcoxon_p: float  # one-sided, H1: median daily Δ > 0
    cluster_ci: tuple[float, float]  # percentile day-cluster bootstrap CI of mean_delta
    cluster_p: float  # one-sided null-centred: (1 + #{m* − m̂ ≥ m̂})/(B+1)
    t_ci: tuple[float, float]  # Student-t CI on delta_per_date (reference)
    n_dates: int
    n_resamples: int


def daily_delta_test(
    baseline: PanelInput,
    candidate: PanelInput,
    *,
    n_resamples: int = DEFAULT_RESAMPLES,
    confidence: float = 0.95,
    seed: SeedLike = None,
) -> DayLevel:
    pa, pb = to_panel(baseline), to_panel(candidate)
    check_same_structure(pa, pb)
    return daily_values_test(pb.daily_totals() - pa.daily_totals(), pa.n_symbols(), dates=pa.dates,
                             n_resamples=n_resamples, confidence=confidence, seed=seed)


def daily_values_test(
    delta_totals: np.ndarray,
    weights: np.ndarray | None = None,
    *,
    dates: list | None = None,
    n_resamples: int = DEFAULT_RESAMPLES,
    confidence: float = 0.95,
    seed: SeedLike = None,
) -> DayLevel:
    """Same test from per-date ΔPnL totals; ``weights`` = symbol-days per date (default 1)."""
    tot = np.asarray(delta_totals, dtype=np.float64).ravel()
    w = np.ones_like(tot) if weights is None else np.asarray(weights, dtype=np.float64).ravel()
    n = tot.size
    if n < 3:
        raise ValueError("need at least 3 dates")
    per_date = tot / w
    mean = float(tot.sum() / w.sum())
    if np.all(per_date == 0):
        wstat, wp = 0.0, 1.0
    else:
        res = sps.wilcoxon(per_date, alternative="greater")
        wstat, wp = float(res.statistic), float(res.pvalue)
    rng = _rng(seed)
    idx = rng.integers(0, n, size=(n_resamples, n))
    reps = tot[idx].sum(axis=1) / w[idx].sum(axis=1)
    a = (1.0 - confidence) / 2.0
    lo, hi = np.quantile(reps, [a, 1.0 - a])
    p_cluster = (1.0 + np.sum(reps - mean >= mean)) / (n_resamples + 1.0)
    m, s = per_date.mean(), per_date.std(ddof=1)
    half = sps.t.ppf(1.0 - a, n - 1) * s / np.sqrt(n)
    return DayLevel(
        dates=list(range(n)) if dates is None else list(dates),
        delta_per_date=per_date,
        mean_delta=mean,
        wilcoxon_statistic=wstat,
        wilcoxon_p=wp,
        cluster_ci=(float(lo), float(hi)),
        cluster_p=float(p_cluster),
        t_ci=(float(m - half), float(m + half)),
        n_dates=n,
        n_resamples=n_resamples,
    )
