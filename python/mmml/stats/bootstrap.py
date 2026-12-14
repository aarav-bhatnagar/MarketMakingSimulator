"""Day-aware stationary block bootstrap for Sharpe ratios (SPEC §8).

See ``NOTES.md`` in this package for the method choices and references. In short:

* resampling: Politis–Romano (1994) stationary bootstrap, Geometric(1/b) block lengths,
  starts uniform over all date-minutes, each block wraps circularly **inside the date it
  starts in**, so no block spans two days. Symbols on the same date are resampled
  jointly (same minutes), see :mod:`mmml.stats.panel`;
* block length: Politis–White (2004) with the PPW (2009) correction; for ΔSharpe it is
  chosen on the ΔPnL series and can be frozen by passing ``block_length``;
* each Sharpe: percentile and BCa (jackknife over within-day blocks or days, never
  minutes) and a studentized interval;
* ΔSharpe (primary): **studentized** paired block bootstrap (Ledoit & Wolf 2008),
  symmetric interval ``Δ̂ ± q_{1-α}(|t*|)·se``; percentile and BCa reported as secondary;
* speed: statistics depend on data only through column sums, so each block is summed in
  O(1) from day-local prefix sums: O(B·N/b) work, no B×N index matrix.
"""

from __future__ import annotations

import math
from collections.abc import Callable, Iterator
from dataclasses import dataclass

import numpy as np
from scipy.signal import lfilter
from scipy.special import ndtr, ndtri

from .autocorr import block_length_from_series
from .metrics import MINUTES_PER_YEAR
from .panel import DayLayout, Panel, PanelInput, check_same_structure, to_panel

DEFAULT_RESAMPLES = 10_000
DEFAULT_SEED = 20_260_101
_CHUNK_ELEMS = 1_000_000  # blocks per chunk (part of the random-stream definition)

SeedLike = int | np.random.Generator | None


def _rng(seed: SeedLike) -> np.random.Generator:
    if isinstance(seed, np.random.Generator):
        return seed
    return np.random.default_rng(DEFAULT_SEED if seed is None else seed)


# --------------------------------------------------------------------------- block draws


def _geometric(rng: np.random.Generator, p: float, size) -> np.ndarray:
    """Geometric(p) on {1, 2, ...} by inversion of an Exp(1) draw (exact:
    P(L > k) = P(E >= k·λ) = (1-p)^k with λ = -log(1-p)); ~2x faster than rng.geometric."""
    lam = -math.log1p(-p)
    return (rng.standard_exponential(size=size) / lam).astype(np.int64) + 1


def _iter_blocks(
    n: int, block_length: float, n_resamples: int, rng: np.random.Generator
) -> Iterator[tuple[np.ndarray, np.ndarray]]:
    """Yield ``(starts, lengths)`` chunks of shape (b, K); each row's lengths sum to n."""
    if block_length < 1.0:
        raise ValueError("block_length must be >= 1")
    p = 1.0 / block_length
    k = n if p >= 1.0 else min(n, int(math.ceil(n * p + 6.0 * math.sqrt(n * p) + 10)))
    chunk = max(1, min(256, _CHUNK_ELEMS // k))
    done = 0
    while done < n_resamples:
        b = min(chunk, n_resamples - done)
        if p >= 1.0:
            lengths = np.ones((b, k), dtype=np.int64)
        else:
            lengths = _geometric(rng, p, (b, k))
            cs = np.cumsum(lengths, axis=1)
            short = np.flatnonzero(cs[:, -1] < n)
            if short.size:  # practically never with the 6-sigma margin; extend those rows
                extra_k = k
                while True:
                    ext = np.concatenate(
                        [lengths[short], _geometric(rng, p, (short.size, extra_k))], axis=1
                    )
                    if np.all(ext.sum(axis=1) >= n):
                        break
                    extra_k *= 2
                lengths = np.concatenate([lengths, np.zeros((b, ext.shape[1] - k), dtype=np.int64)], axis=1)
                lengths[short] = ext
                cs = np.cumsum(lengths, axis=1)
            lengths = np.clip(n - (cs - lengths), 0, lengths)
        starts = rng.integers(0, n, size=lengths.shape, dtype=np.int64)
        yield starts, lengths
        done += b


def stationary_bootstrap_indices(
    day_lengths, block_length: float, n_resamples: int, seed: SeedLike = None
) -> tuple[np.ndarray, np.ndarray]:
    """Explicit resampled row indices ``idx`` and block ids, both (n_resamples, N).

    Same random stream as the fast path for equal seed, block length and N (tested).
    O(n_resamples·N) memory: for tests and small problems.
    """
    lay = DayLayout.from_lengths(day_lengths)
    n = lay.n
    idx_out, bid_out = [], []
    for starts, lengths in _iter_blocks(n, block_length, n_resamples, _rng(seed)):
        b, k = lengths.shape
        fl = lengths.ravel()
        blk = np.repeat(np.arange(b * k, dtype=np.int64), fl)
        first = np.concatenate([[0], np.cumsum(fl)[:-1]])
        within = np.arange(b * n, dtype=np.int64) - np.repeat(first, fl)
        s = starts.ravel()[blk]
        d = lay.day_of[s]
        idx_out.append((lay.starts[d] + (lay.offset_of[s] + within) % lay.lengths[d]).reshape(b, n))
        bid_out.append((blk % k).reshape(b, n))
    return np.concatenate(idx_out), np.concatenate(bid_out)


class _Engine:
    """Per-block column sums for resamples of a (T, m) column matrix on a day layout."""

    def __init__(self, lay: DayLayout, cols: np.ndarray):
        self.lay = lay
        c0 = cols[:, 0]
        # Column 0 is the symbol-minute count per row. If it is the same on every row
        # (same symbols on every date), a block's count is length * c0 and needs no gather.
        self.const_count = float(c0[0]) if np.all(c0 == c0[0]) else None
        self.cols = np.ascontiguousarray(cols.T)  # (m, T)
        self.prefix = np.zeros((cols.shape[1], lay.n + 1))
        np.cumsum(self.cols, axis=1, out=self.prefix[:, 1:])
        self.totals = self.prefix[:, lay.starts + lay.lengths] - self.prefix[:, lay.starts]  # (m, D)

    def block_sums(self, starts: np.ndarray, lengths: np.ndarray, unit: bool) -> np.ndarray:
        """(b, m, K) sums of each block (0 for padding blocks); C-contiguous for BLAS."""
        b, k = starts.shape
        m = self.cols.shape[0]
        out = np.empty((b, m, k))
        first = 0 if self.const_count is None else 1
        if first:
            out[:, 0, :] = lengths * self.const_count
        if unit:
            for c in range(first, m):
                np.take(self.cols[c], starts, out=out[:, c, :])
            return out
        lay = self.lay
        hi = starts + lengths
        o = lay.offset_of[starts]
        nd = lay.lengths[lay.day_of[starts]]
        wrap = np.nonzero(o + lengths > nd)  # block runs past its day end: wrap in-day
        if wrap[0].size:
            d = lay.day_of[starts[wrap]]
            q, r = np.divmod(o[wrap] + lengths[wrap], nd[wrap])
            hi[wrap] = lay.starts[d] + r
        for c in range(first, m):
            pc = self.prefix[c]
            v = out[:, c, :]
            np.subtract(pc[hi], pc[starts], out=v)
            if wrap[0].size:
                v[wrap] += q * self.totals[c, d]
        return out

    def run(self, block_length: float, n_resamples: int, rng, stat: Callable[[np.ndarray], np.ndarray]):
        unit = block_length <= 1.0
        res = [stat(self.block_sums(s, ln, unit)) for s, ln in _iter_blocks(self.lay.n, block_length, n_resamples, rng)]
        return np.concatenate(res, axis=-1)


# --------------------------------------------------------------------------- Sharpe algebra
# Columns per strategy: (x, x²) summed over symbols; column 0 of every matrix is the
# symbol-minute count. Sharpe uses ddof=1 for the estimate, moments for the gradient.


def _sr(n, s1, s2, ann):
    var = np.maximum(s2 - s1 * s1 / n, 0.0) / (n - 1)
    with np.errstate(divide="ignore", invalid="ignore"):
        return (s1 / n) / np.sqrt(var) * ann


def _sr_grad(n, s1, s2, ann):
    """d SR / d (mean x, mean x²), annualised."""
    m1, m2 = s1 / n, s2 / n
    v = np.maximum(m2 - m1 * m1, 1e-300)
    return m2 / v**1.5 * ann, -0.5 * m1 / v**1.5 * ann


def _theta_and_coef(tot, ann, n_strat):
    """θ (Sharpe, or Sharpe_b − Sharpe_a) and the influence coefficients from totals.

    ``tot``: (m, ...) column totals. The delta-method influence of any group of rows with
    column sums ``y`` (count first) is ``c · y``, with ``c`` (m, ...) returned here, so a
    block's influence is linear in its block sums.
    """
    n = tot[0]
    srs, coef = [], [np.zeros_like(n)]
    for j in range(n_strat):
        s1, s2 = tot[1 + 2 * j], tot[2 + 2 * j]
        srs.append(_sr(n, s1, s2, ann))
        g1, g2 = _sr_grad(n, s1, s2, ann)
        sign = 1.0 if (n_strat == 1 or j == 1) else -1.0
        coef[0] = coef[0] - sign * (g1 * s1 / n + g2 * s2 / n)
        coef += [sign * g1, sign * g2]
    theta = srs[0] if n_strat == 1 else srs[1] - srs[0]
    return theta, np.stack(coef)


def _sample_se(cols: np.ndarray, lay: DayLayout, block_length: float, ann: float, n_strat: int) -> float:
    """SE of θ̂ on the original data: delta-method influence series with the kernel
    ``w_k = (1 - 1/b)^k`` within days, the population analogue of the stationary-bootstrap
    variance (Politis & Romano 1994); PSD, and = the i.i.d. variance when b = 1."""
    tot = cols.sum(axis=0)
    _, c = _theta_and_coef(tot, ann, n_strat)
    z = cols @ c
    rho = 1.0 - 1.0 / block_length
    quad = float(z @ z)
    if rho > 0:
        for s, ln in zip(lay.starts, lay.lengths):
            zz = z[s : s + ln]
            u = lfilter([0.0, rho], [1.0, -rho], zz)  # u_t = Σ_{s<t} rho^{t-s} z_s
            quad += 2.0 * float(zz @ u)
    return math.sqrt(max(quad, 0.0)) / tot[0]


def _jackknife(cols, lay: DayLayout, block_length: float, unit: str, ann, n_strat) -> float:
    """BCa acceleration from a delete-one-unit jackknife; units are within-day blocks of
    length round(b) or whole days (never single minutes unless b rounds to 1)."""
    if unit == "day":
        if lay.n_days < 3:
            raise ValueError("day jackknife needs at least 3 days")
        units = lay.day_of
    elif unit == "block":
        h = max(1, int(round(block_length)))
        per_day = -(-lay.lengths // h)
        units = np.concatenate([[0], np.cumsum(per_day)[:-1]])[lay.day_of] + lay.offset_of // h
    else:
        raise ValueError("jackknife must be 'block' or 'day'")
    nu = int(units.max()) + 1
    us = np.zeros((nu, cols.shape[1]))
    np.add.at(us, units, cols)
    jk = (cols.sum(axis=0) - us).T
    th, _ = _theta_and_coef(jk, ann, n_strat)
    u = th.mean() - th
    den = 6.0 * np.sum(u**2) ** 1.5
    return float(np.sum(u**3) / den) if den > 0 else 0.0


def _percentile_ci(reps, confidence):
    a = (1.0 - confidence) / 2.0
    lo, hi = np.quantile(reps, [a, 1.0 - a])
    return float(lo), float(hi)


def _bca_ci(reps, theta_hat, accel, confidence):
    b = reps.size
    frac = (np.sum(reps < theta_hat) + 0.5 * np.sum(reps == theta_hat)) / b
    z0 = float(ndtri(min(max(frac, 0.5 / b), 1.0 - 0.5 / b)))
    a = (1.0 - confidence) / 2.0
    out = []
    for z_a in (ndtri(a), ndtri(1.0 - a)):
        num = z0 + z_a
        den = 1.0 - accel * num
        q = float(ndtr(z0 + num / den)) if den > 0 else (1.0 if num > 0 else 0.0)
        out.append(float(np.quantile(reps, min(max(q, 0.0), 1.0))))
    return (out[0], out[1]), z0


# --------------------------------------------------------------------------- core runner


@dataclass(frozen=True)
class _Boot:
    theta: float
    se: float
    reps: np.ndarray
    tstats: np.ndarray
    accel: float
    block_length: float


def _bootstrap(lay, cols, n_strat, block_length, n_resamples, rng, ann, jackknife, studentize=True, engine_cols=None):
    tot = cols.sum(axis=0)
    theta = float(_theta_and_coef(tot, ann, n_strat)[0])
    se = _sample_se(cols, lay, block_length, ann, n_strat)

    def stat(blk):  # blk: (b, m, K) block sums
        t = blk.sum(axis=-1).T  # (m, b)
        th, c = _theta_and_coef(t, ann, n_strat)  # c: (m, b)
        if not studentize:
            return np.stack([th, np.full(th.shape, np.nan)])
        mom = blk @ blk.transpose(0, 2, 1)  # (b, m, m): Σ_j y_j y_jᵀ
        cb = c.T[:, :, None]  # (b, m, 1)
        zz = (cb.transpose(0, 2, 1) @ mom @ cb)[:, 0, 0]  # Σ_j (c·y_j)²
        return np.stack([th, np.sqrt(np.maximum(zz, 0.0)) / t[0]])

    if engine_cols is None:
        out = _Engine(lay, cols).run(block_length, n_resamples, rng, stat)
    else:  # unpaired: independent draws per strategy (diagnostic only)
        parts = [_Engine(lay, c).run(block_length, n_resamples, rng, lambda blk: blk.sum(axis=-1).T) for c in engine_cols]
        t = np.concatenate([parts[0], parts[1][1:]])
        th, _ = _theta_and_coef(t, ann, n_strat)
        out = np.stack([th, np.full(th.shape, np.nan)])
    reps, se_b = out
    ok = np.isfinite(reps)
    reps, se_b = reps[ok], se_b[ok]
    with np.errstate(divide="ignore", invalid="ignore"):
        tstats = np.where(se_b > 0, (reps - theta) / se_b, 0.0)
    accel = _jackknife(cols, lay, block_length, jackknife, ann, n_strat)
    return _Boot(theta, se, reps, tstats, accel, block_length)


def _studentized(boot: _Boot, confidence):
    """Symmetric studentized interval (Ledoit & Wolf 2008) and t-based p-values."""
    if boot.se == 0.0:
        return (boot.theta, boot.theta), (1.0 if boot.theta <= 0 else 0.0), (1.0 if boot.theta == 0 else 0.0)
    qa = float(np.quantile(np.abs(boot.tstats), confidence))
    t_hat = boot.theta / boot.se
    bplus = boot.tstats.size + 1.0
    p_one = (1.0 + np.sum(boot.tstats >= t_hat)) / bplus
    p_two = (1.0 + np.sum(np.abs(boot.tstats) >= abs(t_hat))) / bplus
    return (boot.theta - qa * boot.se, boot.theta + qa * boot.se), float(p_one), float(p_two)


# --------------------------------------------------------------------------- public API


@dataclass(frozen=True)
class SharpeCI:
    sharpe: float  # pooled annualised Sharpe on the original data
    ci_percentile: tuple[float, float]
    ci_bca: tuple[float, float]
    ci_studentized: tuple[float, float]
    se: float  # kernel (delta-method) SE on the original data
    se_boot: float  # std of bootstrap replicates
    block_length: float
    confidence: float
    n_resamples: int
    z0: float
    acceleration: float
    replicates: np.ndarray | None = None


@dataclass(frozen=True)
class SharpeDiff:
    sharpe_baseline: float
    sharpe_candidate: float
    delta: float  # candidate − baseline
    ci_studentized: tuple[float, float]  # PRIMARY (Ledoit–Wolf, symmetric)
    p_value: float  # PRIMARY: one-sided studentized, H1: Δ > 0
    p_value_two_sided: float  # studentized, H1: Δ ≠ 0 (Ledoit–Wolf)
    ci_percentile: tuple[float, float]
    ci_bca: tuple[float, float]
    p_value_basic: float  # null-centred percentile: (1 + #{Δ*−Δ̂ ≥ Δ̂})/(B+1)
    se: float
    se_boot: float
    block_length: float
    confidence: float
    n_resamples: int
    paired: bool
    replicates: np.ndarray | None = None


def _cols(panel: Panel) -> np.ndarray:
    return np.column_stack([panel.count_col(), panel.sum_col(1), panel.sum_col(2)])


def sharpe_ci(
    data: PanelInput,
    *,
    n_resamples: int = DEFAULT_RESAMPLES,
    block_length: float | None = None,
    confidence: float = 0.95,
    seed: SeedLike = None,
    periods_per_year: float = MINUTES_PER_YEAR,
    jackknife: str = "block",
    keep_replicates: bool = False,
) -> SharpeCI:
    """CIs for the annualised Sharpe of a per-day list or ``{(symbol, date): series}``.

    Multi-symbol input gives the pooled Sharpe over all symbol-minutes, with dates
    resampled jointly. ``block_length=None`` → Politis–White on the per-row Σ-over-symbols
    PnL; ``block_length=1`` is the i.i.d. bootstrap.
    """
    panel = to_panel(data)
    lay = panel.layout
    cols = _cols(panel)
    b = float(block_length) if block_length is not None else block_length_from_series(cols[:, 1], lay).stationary
    ann = math.sqrt(periods_per_year)
    bt = _bootstrap(lay, cols, 1, b, n_resamples, _rng(seed), ann, jackknife)
    bca, z0 = _bca_ci(bt.reps, bt.theta, bt.accel, confidence)
    stud, _, _ = _studentized(bt, confidence)
    return SharpeCI(
        sharpe=bt.theta,
        ci_percentile=_percentile_ci(bt.reps, confidence),
        ci_bca=bca,
        ci_studentized=stud,
        se=bt.se,
        se_boot=float(bt.reps.std(ddof=1)),
        block_length=b,
        confidence=confidence,
        n_resamples=int(bt.reps.size),
        z0=z0,
        acceleration=bt.accel,
        replicates=bt.reps if keep_replicates else None,
    )


def sharpe_diff_ci(
    baseline: PanelInput,
    candidate: PanelInput,
    *,
    n_resamples: int = DEFAULT_RESAMPLES,
    block_length: float | None = None,
    confidence: float = 0.95,
    seed: SeedLike = None,
    periods_per_year: float = MINUTES_PER_YEAR,
    jackknife: str = "block",
    paired: bool = True,
    keep_replicates: bool = False,
) -> SharpeDiff:
    """ΔSharpe = Sharpe(candidate) − Sharpe(baseline) on the same (symbol, date) minutes.

    Primary result: studentized paired block bootstrap (``ci_studentized``, ``p_value``).
    ``block_length=None`` → Politis–White on the ΔPnL series (Σ over symbols per row);
    pass the frozen value to reuse it. ``paired=False`` resamples the two strategies
    independently; it is a diagnostic showing what pairing buys and is not valid here.
    """
    pa, pb = to_panel(baseline), to_panel(candidate)
    check_same_structure(pa, pb)
    lay = pa.layout
    ca, cb = _cols(pa), _cols(pb)
    cols = np.column_stack([ca, cb[:, 1:]])
    if block_length is None:
        b = block_length_from_series(cb[:, 1] - ca[:, 1], lay).stationary
    else:
        b = float(block_length)
    ann = math.sqrt(periods_per_year)
    rng = _rng(seed)
    bt = _bootstrap(lay, cols, 2, b, n_resamples, rng, ann, jackknife, engine_cols=None if paired else [ca, cb])
    bca, _ = _bca_ci(bt.reps, bt.theta, bt.accel, confidence)
    if paired:
        stud, p_one, p_two = _studentized(bt, confidence)
    else:
        stud, p_one, p_two = (float("nan"), float("nan")), float("nan"), float("nan")
    tot = cols.sum(axis=0)
    return SharpeDiff(
        sharpe_baseline=float(_sr(tot[0], tot[1], tot[2], ann)),
        sharpe_candidate=float(_sr(tot[0], tot[3], tot[4], ann)),
        delta=bt.theta,
        ci_studentized=stud,
        p_value=p_one,
        p_value_two_sided=p_two,
        ci_percentile=_percentile_ci(bt.reps, confidence),
        ci_bca=bca,
        p_value_basic=float((1.0 + np.sum(bt.reps - bt.theta >= bt.theta)) / (bt.reps.size + 1.0)),
        se=bt.se,
        se_boot=float(bt.reps.std(ddof=1)),
        block_length=b,
        confidence=confidence,
        n_resamples=int(bt.reps.size),
        paired=paired,
        replicates=bt.reps if keep_replicates else None,
    )


def lo_sharpe_se(sharpe_per_period: float, n: int, periods_per_year: float = MINUTES_PER_YEAR) -> float:
    """Lo (2002) / Jobson–Korkie i.i.d.-normal SE of the annualised Sharpe:
    ``sqrt((1 + SR²/2)/n) · sqrt(periods_per_year)`` with SR per period."""
    return math.sqrt((1.0 + 0.5 * sharpe_per_period**2) / n) * math.sqrt(periods_per_year)
