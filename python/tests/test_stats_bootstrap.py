"""Deterministic unit tests of the bootstrap machinery (Monte Carlo coverage: test_stats_coverage.py)."""

import math

import numpy as np
import pytest
from scipy.signal import lfilter

from mmml.stats import (
    daily_delta_test,
    lo_sharpe_se,
    optimal_block_length,
    sharpe,
    sharpe_ci,
    sharpe_diff_ci,
    stationary_bootstrap_indices,
)
from mmml.stats.bootstrap import _Engine, _rng
from mmml.stats.panel import DayLayout, to_panel


def ar1(rng, n, phi, mu=0.0):
    return lfilter([1.0], [1.0, -phi], rng.normal(size=n)) + mu


@pytest.mark.parametrize("block_length", [1.0, 4.0, 20.0, 400.0])
def test_no_block_spans_two_days(block_length):
    lengths = [50, 7, 300, 1, 120]  # includes days shorter than the mean block (wraps)
    lay = DayLayout.from_lengths(lengths)
    idx, bid = stationary_bootstrap_indices(lengths, block_length, 40, seed=5)
    assert idx.shape == (40, sum(lengths))
    day = lay.day_of[idx]
    same_block = bid[:, 1:] == bid[:, :-1]
    # inside a block: same day, and the next minute of that day (circular within the day)
    assert np.all(day[:, 1:][same_block] == day[:, :-1][same_block])
    nxt = lay.starts[day[:, :-1]] + (lay.offset_of[idx[:, :-1]] + 1) % lay.lengths[day[:, :-1]]
    assert np.all(idx[:, 1:][same_block] == nxt[same_block])
    if block_length > 1:
        assert same_block.mean() > 0.5 * (1 - 1 / block_length)  # blocks really are long


def test_marginal_is_uniform():
    idx, _ = stationary_bootstrap_indices([30, 10, 60], 8.0, 4000, seed=1)
    counts = np.bincount(idx.ravel(), minlength=100) / idx.size
    assert np.allclose(counts, 0.01, rtol=0.08)


def test_fast_sums_equal_materialised_indices():
    rng = np.random.default_rng(0)
    lengths = [40, 9, 75]
    x = rng.normal(size=sum(lengths))
    lay = DayLayout.from_lengths(lengths)
    for b in (1.0, 6.0, 50.0):
        idx, _ = stationary_bootstrap_indices(lengths, b, 300, seed=11)
        cols = np.column_stack([np.ones_like(x), x, x * x])
        fast = _Engine(lay, cols).run(b, 300, _rng(11), lambda blk: blk.sum(axis=-1).T)
        assert np.allclose(fast[0], x.size)
        assert np.allclose(fast[1], x[idx].sum(axis=1))
        assert np.allclose(fast[2], (x[idx] ** 2).sum(axis=1))


def test_iid_bootstrap_matches_lo_standard_error():
    rng = np.random.default_rng(42)
    days = [rng.normal(0.01, 1.0, 1440) for _ in range(20)]
    r = sharpe_ci(days, n_resamples=2000, seed=1)
    lo = lo_sharpe_se(0.01, 28_800)
    assert r.block_length == 1.0  # PW finds no dependence in i.i.d. data
    assert r.sharpe == pytest.approx(sharpe(days))
    assert r.se_boot == pytest.approx(lo, rel=0.06)
    assert r.se == pytest.approx(lo, rel=0.03)  # analytic delta-method SE on the sample
    for lo_, hi_ in (r.ci_percentile, r.ci_bca, r.ci_studentized):
        assert hi_ - lo_ == pytest.approx(2 * 1.96 * lo, rel=0.08)


def test_block_length_grows_with_phi():
    rng = np.random.default_rng(7)
    n = 20_000
    bs = [optimal_block_length(np.array_split(ar1(rng, n, phi), 10)).stationary for phi in (0.0, 0.3, 0.6, 0.9)]
    assert bs[0] == 1.0 and all(b2 > b1 for b1, b2 in zip(bs, bs[1:]))
    theory = (2 * 0.6 / (1 - 0.36)) ** (2 / 3) * n ** (1 / 3)
    assert bs[2] == pytest.approx(theory, rel=0.35)


def test_determinism():
    rng = np.random.default_rng(1)
    a = [rng.normal(size=300) for _ in range(4)]
    b = [d + rng.normal(0.1, 0.5, 300) for d in a]
    r1 = sharpe_diff_ci(a, b, n_resamples=500, seed=9, keep_replicates=True)
    r2 = sharpe_diff_ci(a, b, n_resamples=500, seed=9, keep_replicates=True)
    r3 = sharpe_diff_ci(a, b, n_resamples=500, seed=10, keep_replicates=True)
    assert np.array_equal(r1.replicates, r2.replicates) and r1.ci_studentized == r2.ci_studentized
    assert not np.array_equal(r1.replicates, r3.replicates)


def test_paired_identical_series_gives_zero_interval():
    rng = np.random.default_rng(2)
    a = [rng.normal(0.02, 1, 500) for _ in range(5)]
    r = sharpe_diff_ci(a, [d.copy() for d in a], n_resamples=500, seed=1)
    assert r.delta == 0.0
    assert r.ci_studentized == (0.0, 0.0) and r.ci_percentile == (0.0, 0.0) and r.ci_bca == (0.0, 0.0)
    assert r.p_value == 1.0 and r.p_value_basic == 1.0


def test_pairing_tightens_correlated_strategies():
    rng = np.random.default_rng(3)
    a = [rng.normal(0.01, 1, 1000) for _ in range(8)]
    b = [d + rng.normal(0, 0.1, d.size) for d in a]  # corr ≈ 0.995
    paired = sharpe_diff_ci(a, b, n_resamples=1000, block_length=1, seed=1)
    unpaired = sharpe_diff_ci(a, b, n_resamples=1000, block_length=1, seed=1, paired=False)
    w = lambda ci: ci[1] - ci[0]  # noqa: E731
    assert w(paired.ci_percentile) < 0.2 * w(unpaired.ci_percentile)
    assert w(paired.ci_studentized) < 0.2 * w(unpaired.ci_percentile)


def test_planted_improvement_is_detected():
    rng = np.random.default_rng(4)
    a = [ar1(rng, 1410, 0.3) for _ in range(8)]
    b = [d + 0.04 + 0.3 * ar1(rng, d.size, 0.3) for d in a]  # same noise + edge
    r = sharpe_diff_ci(a, b, n_resamples=2000, seed=1)
    assert r.delta > 0 and r.ci_studentized[0] > 0 and r.ci_bca[0] > 0
    assert r.p_value < 0.01 and r.p_value_basic < 0.01
    d = daily_delta_test(a, b, n_resamples=2000, seed=1)
    assert d.wilcoxon_p < 0.01 and d.cluster_ci[0] > 0 and d.cluster_p < 0.01


def test_joint_symbol_panel():
    rng = np.random.default_rng(5)
    dates = ["2025-01-01", "2025-02-01", "2025-03-01", "2025-04-01"]
    common = {d: rng.normal(size=200) for d in dates}
    data = {}
    for d in dates:  # BTC and ETH share a common component on each date
        data[("BTC", d)] = 0.02 + common[d] + 0.5 * rng.normal(size=200)
        data[("ETH", d)] = 0.01 + common[d] + 0.5 * rng.normal(size=200)
    p = to_panel(data)
    assert p.dates == dates and p.symbols[0] == ["BTC", "ETH"] and p.layout.n == 800
    r = sharpe_ci(data, n_resamples=500, seed=1)
    assert r.sharpe == pytest.approx(sharpe(list(data.values())))  # pooled over symbol-days
    # one symbol in mapping form == list form
    one = {("BTC", d): data[("BTC", d)] for d in dates}
    r1 = sharpe_ci(one, n_resamples=300, seed=2)
    r2 = sharpe_ci([data[("BTC", d)] for d in dates], n_resamples=300, seed=2)
    assert r1 == r2
    # resampling dates jointly keeps the cross-symbol correlation: wider than treating
    # the 8 symbol-days as independent days
    indep = sharpe_ci(list(data.values()), n_resamples=500, seed=1, block_length=r.block_length)
    assert r.se_boot > 1.15 * indep.se_boot
    with pytest.raises(ValueError):
        to_panel({("BTC", "d1"): np.ones(3), ("ETH", "d1"): np.ones(4)})
    with pytest.raises(ValueError):
        sharpe_diff_ci(one, data)
