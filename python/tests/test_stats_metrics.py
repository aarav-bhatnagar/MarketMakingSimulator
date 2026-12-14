import math

import numpy as np
import pytest

from mmml.stats import (
    adverse_selection,
    holm,
    inventory_stats,
    maker_ratio,
    max_drawdown,
    mid_asof,
    pnl_summary,
    sharpe,
    sharpe_lo_adjusted,
    sharpe_per_day,
    split_by_day,
    spread_captured,
)


def test_sharpe_concatenates_days_and_annualises():
    days = [np.array([1.0, 2.0, 3.0]), np.array([4.0, -1.0])]
    x = np.array([1.0, 2.0, 3.0, 4.0, -1.0])
    assert sharpe(days) == pytest.approx(x.mean() / x.std(ddof=1) * math.sqrt(525_600))
    assert sharpe(days, periods_per_year=1) == pytest.approx(x.mean() / x.std(ddof=1))
    assert math.isnan(sharpe([np.ones(5)]))
    per = sharpe_per_day(days, periods_per_year=1)
    assert per[0] == pytest.approx(2.0 / 1.0) and per[1] == pytest.approx(1.5 / np.std([4, -1], ddof=1))


def test_pnl_summary_and_split():
    days = split_by_day(np.array([1.0, -2.0, 3.0, 5.0]), np.array([7, 7, 8, 8]))
    s = pnl_summary(days)
    assert s.total == 7.0 and list(s.per_day) == [-1.0, 8.0] and s.n_days == 2 and s.n_obs == 4
    with pytest.raises(ValueError):
        split_by_day(np.zeros(3), np.array([2, 1, 1]))


def test_max_drawdown_hand_case():
    # path: 0, 1, 3, 0, -1, 2, 1  -> peak 3 (idx 2), trough -1 (idx 4), dd 4
    dd = max_drawdown([np.array([1.0, 2.0, -3.0]), np.array([-1.0, 3.0, -1.0])])
    assert (dd.max_drawdown, dd.peak_index, dd.trough_index) == (4.0, 2, 4)
    assert max_drawdown(np.array([-2.0, 1.0])).max_drawdown == 2.0  # loss from the start counts
    assert max_drawdown(np.array([1.0, 1.0])).max_drawdown == 0.0


def test_inventory_and_maker():
    st = inventory_stats(np.array([0.0, 2.0, -3.0, 3.0]), q_max=3.0)
    assert st.mean_abs == 2.0 and st.max_abs == 3.0 and st.time_at_limit == 0.5
    st = inventory_stats(np.array([1.0, 3.0]), q_max=3.0, dt=np.array([3.0, 1.0]))
    assert st.mean_abs == 1.5 and st.time_at_limit == 0.25
    assert maker_ratio(np.array([1, 1, 0, 1])) == 0.75
    assert maker_ratio(np.array([1, 0]), qty=np.array([1.0, 3.0])) == 0.25
    assert math.isnan(maker_ratio(np.array([], dtype=bool)))


def test_adverse_selection_alignment_is_backward_and_stops_at_data_end():
    ns = 1_000_000_000
    mid_ts = np.array([0, 1, 2, 3]) * ns
    mid_px = np.array([100.0, 101.0, 99.0, 98.0])
    assert np.allclose(mid_asof(mid_ts, mid_px, np.array([0, ns // 2, 3 * ns])), [100.0, 100.0, 98.0])
    assert np.isnan(mid_asof(mid_ts, mid_px, np.array([-1, 3 * ns + 1]))).all()
    fills = np.array([ns // 2, 2 * ns, 2 * ns + 1])  # last: t+1s beyond data end -> NaN
    side = np.array([1, -1, 1])
    a = adverse_selection(fills, side, mid_ts, mid_px, fill_px=np.array([99.5, 99.5, 98.0]))
    # fill 0: buy, mid 100 -> mid(1.5 s) = 101 => +1; fill 1: sell, 99 -> 98 => +1
    assert np.allclose(a.mid_move[:2], [1.0, 1.0]) and np.isnan(a.mid_move[2])
    assert a.n_valid == 2 and a.mean_mid_move == 1.0
    assert np.allclose(a.markout[:2], [1.5, 1.5])
    assert np.allclose(spread_captured(side, np.array([99.5, 99.5, 98.0]), np.array([100, 99, 98])), [0.5, 0.5, 0])


def test_lo_adjusted_sharpe():
    rng = np.random.default_rng(3)
    x = rng.normal(0.05, 1.0, 20_000)
    lo = sharpe_lo_adjusted([x])
    assert lo.max_lag == 0 and lo.sharpe_adjusted == pytest.approx(lo.sharpe_iid)
    # AR(1), phi=0.5: eta ≈ sqrt(q)·sqrt((1-phi)/(1+phi)) for large q
    from scipy.signal import lfilter

    y = lfilter([1.0], [1.0, -0.5], rng.normal(size=50_000)) + 0.05
    lo = sharpe_lo_adjusted([y], periods_per_year=525_600, max_lag=40)
    assert lo.eta / math.sqrt(525_600) == pytest.approx(math.sqrt(1 / 3), rel=0.08)
    assert lo.sharpe_adjusted < lo.sharpe_iid


def test_holm():
    adj, rej = holm([0.01, 0.04, 0.03, 0.005])
    # sorted: .005*4=.02, .01*3=.03, .03*2=.06, .04*1=.04 -> monotone .06
    assert np.allclose(adj, [0.03, 0.06, 0.06, 0.02])
    assert list(rej) == [True, False, False, True]
    assert np.allclose(holm([0.9, 0.8])[0], [1.0, 1.0])
