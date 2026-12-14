"""Within-day autocovariances, Politis–White block length, Lo (2002) adjusted Sharpe."""

from __future__ import annotations

import math
from dataclasses import dataclass

import numpy as np

from .metrics import MINUTES_PER_YEAR, DaysLike, as_day_list
from .panel import DayLayout


def pooled_autocov(x: np.ndarray, lay: DayLayout, max_lag: int) -> np.ndarray:
    """gamma(k), k = 0..max_lag, from within-day lag pairs only (divisor N, global mean)."""
    e = x - x.mean()
    n = e.size
    g = np.zeros(max_lag + 1)
    g[0] = e @ e / n
    for k in range(1, min(max_lag, n - 1) + 1):
        same = lay.day_of[:-k] == lay.day_of[k:]
        g[k] = (e[:-k][same] @ e[k:][same]) / n
    return g


@dataclass(frozen=True)
class BlockLength:
    stationary: float  # b_SB: mean block length for the stationary bootstrap
    circular: float  # b_CB (reference only)
    m_hat: int
    bandwidth: int  # M = 2 m_hat


def block_length_from_series(x: np.ndarray, lay: DayLayout) -> BlockLength:
    """Politis–White (2004) selector with the Patton–Politis–White (2009) correction.

    ``K_N = max(5, ceil(sqrt(log10 N)))``, ``m_max = ceil(sqrt N) + K_N``, bound
    ``2 sqrt(log10(N)/N)``; ``m_hat`` = first m with |rho(m+1..m+K_N)| all below the bound,
    ``M = min(2 m_hat, m_max)``; flat-top window; ``g = Σ λ γ``, ``G = Σ λ |k| γ``;
    ``b_SB = (2G²/D_SB)^{1/3} N^{1/3}``, ``D_SB = 2g²``; ``D_CB = (4/3)g²``.
    Clipped to ``[1, min(3 sqrt N, N/3, longest day)]``; ``m_hat = 0`` gives b = 1.
    """
    n = x.size
    if n < 8:
        raise ValueError("need at least 8 observations for block-length selection")
    k_n = max(5, math.ceil(math.sqrt(math.log10(n))))
    m_max = math.ceil(math.sqrt(n)) + k_n
    gam = pooled_autocov(x, lay, m_max + k_n)
    b_max = max(1.0, min(3.0 * math.sqrt(n), n / 3.0, float(lay.lengths.max())))
    if gam[0] <= 0:
        return BlockLength(1.0, 1.0, 0, 0)
    insignificant = np.abs(gam[1:] / gam[0]) < 2.0 * math.sqrt(math.log10(n) / n)
    m_hat = next((m for m in range(m_max + 1) if np.all(insignificant[m : m + k_n])), m_max)
    big_m = min(2 * m_hat, m_max)
    if big_m == 0:
        return BlockLength(1.0, 1.0, 0, 0)
    k = np.arange(1, big_m + 1)
    t = k / big_m
    lam = np.where(t <= 0.5, 1.0, 2.0 * (1.0 - t))
    g = gam[0] + 2.0 * np.sum(lam * gam[1 : big_m + 1])
    big_g = 2.0 * np.sum(lam * k * gam[1 : big_m + 1])
    if g <= 0:
        return BlockLength(b_max, b_max, m_hat, big_m)
    clip = lambda b: float(min(max(b, 1.0), b_max))  # noqa: E731
    b_sb = (2.0 * big_g**2 / (2.0 * g**2)) ** (1 / 3) * n ** (1 / 3)
    b_cb = (2.0 * big_g**2 / ((4.0 / 3.0) * g**2)) ** (1 / 3) * n ** (1 / 3)
    return BlockLength(clip(b_sb), clip(b_cb), m_hat, big_m)


def optimal_block_length(days: DaysLike) -> BlockLength:
    """Politis–White block length of a single-symbol per-day series list."""
    dl = as_day_list(days)
    return block_length_from_series(np.concatenate(dl), DayLayout.from_lengths([d.size for d in dl]))


@dataclass(frozen=True)
class LoSharpe:
    sharpe_iid: float  # mean/std * sqrt(q)
    sharpe_adjusted: float  # Lo (2002) eta(q) * SR_period
    eta: float
    max_lag: int
    rho: np.ndarray  # rho_1..rho_max_lag (within-day)


def sharpe_lo_adjusted(
    days: DaysLike, periods_per_year: float = MINUTES_PER_YEAR, max_lag: int | None = None
) -> LoSharpe:
    """Lo (2002) autocorrelation-adjusted annualised Sharpe.

    ``SR_q = eta(q) SR``, ``eta(q) = q / sqrt(q + 2 Σ_{k=1}^{q-1} (q-k) rho_k)`` with
    ``q = periods_per_year``. ``rho_k`` (within-day, pooled) is used up to ``max_lag`` and
    taken as 0 beyond; the default ``max_lag`` is the Politis–White bandwidth M (the lags
    with significant autocorrelation; 0 => no adjustment).
    """
    dl = as_day_list(days)
    lay = DayLayout.from_lengths([d.size for d in dl])
    x = np.concatenate(dl)
    if max_lag is None:
        max_lag = block_length_from_series(x, lay).bandwidth
    sd = x.std(ddof=1)
    sr = x.mean() / sd if sd > 0 else float("nan")
    q = float(periods_per_year)
    if max_lag > 0:
        gam = pooled_autocov(x, lay, max_lag)
        rho = gam[1:] / gam[0]
    else:
        rho = np.zeros(0)
    k = np.arange(1, rho.size + 1)
    den = q + 2.0 * np.sum((q - k) * rho)
    eta = q / math.sqrt(den) if den > 0 else float("nan")
    return LoSharpe(float(sr * math.sqrt(q)), float(sr * eta), float(eta), int(max_lag), rho)
