"""Monte Carlo coverage of the bootstrap intervals on synthetic data with known truth.

Default sizes keep the file at a few seconds. For the larger runs quoted in
python/mmml/stats/NOTES.md:  PYTHONPATH=python .venv/Scripts/python python/tests/test_stats_coverage.py
"""

import math
import sys

import numpy as np
from scipy.signal import lfilter

from mmml.stats import daily_values_test, sharpe_ci, sharpe_diff_ci

LEVEL = 0.95


def _ar1(rng, n, phi):
    # stationary start: scale the first innovation
    e = rng.normal(size=n)
    e[0] /= math.sqrt(1 - phi * phi)
    return lfilter([1.0], [1.0, -phi], e)


def _days(x, n_days):
    return np.array_split(x, n_days)


def _covers(ci, truth):
    return ci[0] <= truth <= ci[1]


def sharpe_coverage(phi, reps, n, n_days, n_boot, mu=0.05, block_length=None, seed=0):
    """Coverage of the Sharpe CIs (percentile, BCa, studentized) for AR(1) + mu."""
    rng = np.random.default_rng(seed)
    truth = mu * math.sqrt(1 - phi * phi)  # mean / sd, periods_per_year = 1
    hits = np.zeros(3)
    bls = []
    for r in range(reps):
        x = _ar1(rng, n, phi) + mu
        res = sharpe_ci(_days(x, n_days), n_resamples=n_boot, block_length=block_length,
                        seed=r, periods_per_year=1)
        hits += [_covers(res.ci_percentile, truth), _covers(res.ci_bca, truth), _covers(res.ci_studentized, truth)]
        bls.append(res.block_length)
    return dict(zip(("percentile", "bca", "studentized"), hits / reps)) | {"mean_b": float(np.mean(bls))}


def diff_coverage(phi, reps, n, n_days, n_boot, seed=0):
    """Coverage of paired ΔSharpe CIs: a = mu_a + u, b = a + c + v, u, v independent AR(1)."""
    rng = np.random.default_rng(seed)
    mu_a, mu_c, s_v = 0.03, 0.02, 0.5
    var_u = 1 / (1 - phi * phi)
    truth = (mu_a + mu_c) / math.sqrt(var_u * (1 + s_v**2)) - mu_a / math.sqrt(var_u)
    hits = np.zeros(3)
    for r in range(reps):
        a = _ar1(rng, n, phi) + mu_a
        b = a + mu_c + s_v * _ar1(rng, n, phi)
        res = sharpe_diff_ci(_days(a, n_days), _days(b, n_days), n_resamples=n_boot, seed=r, periods_per_year=1)
        hits += [_covers(res.ci_percentile, truth), _covers(res.ci_bca, truth), _covers(res.ci_studentized, truth)]
    return dict(zip(("percentile", "bca", "studentized"), hits / reps))


def day_level_mc(reps, n_days, n_boot, mu, seed=0):
    """Daily ΔPnL ~ N(mu, 1) i.i.d.: CI coverage of the cluster bootstrap and t interval,
    and rejection rates at 5 % of the Wilcoxon and cluster one-sided tests."""
    rng = np.random.default_rng(seed)
    cov = np.zeros(2)
    rej = np.zeros(2)
    for r in range(reps):
        d = rng.normal(mu, 1.0, n_days)
        res = daily_values_test(d, n_resamples=n_boot, seed=r)
        cov += [_covers(res.cluster_ci, mu), _covers(res.t_ci, mu)]
        rej += [res.wilcoxon_p <= 0.05, res.cluster_p <= 0.05]
    return {"cov_cluster": cov[0] / reps, "cov_t": cov[1] / reps, "rej_wilcoxon": rej[0] / reps, "rej_cluster": rej[1] / reps}


# ----------------------------------------------------------------------------- tests
# 300 replications: the MC standard error of a 95 % coverage is ~1.3 points.


def test_iid_sharpe_coverage_near_nominal():
    c = sharpe_coverage(phi=0.0, reps=300, n=1000, n_days=5, n_boot=299)
    for k in ("percentile", "bca", "studentized"):
        assert abs(c[k] - LEVEL) <= 0.04, c


def test_ar1_block_bootstrap_beats_iid_which_undercovers():
    blk = sharpe_coverage(phi=0.5, reps=300, n=2000, n_days=4, n_boot=299, seed=1)
    iid = sharpe_coverage(phi=0.5, reps=150, n=2000, n_days=4, n_boot=199, block_length=1.0, seed=1)
    assert iid["percentile"] < 0.85 and iid["studentized"] < 0.85, iid  # theory ≈ 0.74
    assert blk["mean_b"] > 5
    for k in ("percentile", "studentized"):
        assert blk[k] >= 0.88 and blk[k] > iid[k] + 0.08, (blk, iid)


def test_ar1_paired_diff_coverage():
    c = diff_coverage(phi=0.5, reps=200, n=2000, n_days=4, n_boot=299, seed=2)
    assert c["studentized"] >= 0.88 and c["percentile"] >= 0.87, c


def test_day_level_n8():
    null = day_level_mc(reps=600, n_days=8, n_boot=999, mu=0.0, seed=3)
    assert null["rej_wilcoxon"] <= 0.075, null  # exact test: size ≤ 5 % up to MC error
    assert null["cov_t"] >= 0.92, null
    assert null["cov_cluster"] >= 0.82, null  # known small-n under-coverage, measured
    alt = day_level_mc(reps=300, n_days=8, n_boot=999, mu=1.0, seed=4)
    assert alt["rej_wilcoxon"] > 0.5, alt


if __name__ == "__main__":  # larger runs for the notes
    reps = int(sys.argv[1]) if len(sys.argv) > 1 else 1000
    print("iid  n=1000/5d     ", sharpe_coverage(0.0, reps, 1000, 5, 999))
    for phi in (0.3, 0.5):
        print(f"AR{phi} n=2000/4d SB ", sharpe_coverage(phi, reps, 2000, 4, 999, seed=1))
        print(f"AR{phi} n=2000/4d iid", sharpe_coverage(phi, reps // 2, 2000, 4, 499, block_length=1.0, seed=1))
    print("AR0.5 diff        ", diff_coverage(0.5, reps, 2000, 4, 999, seed=2))
    print("AR0.5 diff n=11280/8d", diff_coverage(0.5, reps // 4, 11280, 8, 999, seed=5))
    print("day n=8 null      ", day_level_mc(reps * 2, 8, 1999, 0.0, seed=3))
    print("day n=8 mu=1      ", day_level_mc(reps, 8, 1999, 1.0, seed=4))
    print("day n=16 null     ", day_level_mc(reps * 2, 16, 1999, 0.0, seed=6))
