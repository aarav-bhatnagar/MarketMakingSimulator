"""Fill-quality model: label and feature alignment, side symmetry, gate values, interpolation."""

import numpy as np
import pandas as pd
import pytest

from mmml.ml import fill_quality as fq
from mmml.ml.featio import CONTRACT_COLUMNS, FULL_FEATURES, FeatureDay

STEP, TICK = 100_000, 0.5


def make_day(n=3000, seed=0, gaps=()):
    rng = np.random.default_rng(seed)
    x = rng.normal(size=(n, len(CONTRACT_COLUMNS)))
    x[:, 0] = np.arange(1, n + 1) * STEP
    x[:, 1] = (20_000 + np.cumsum(rng.integers(-1, 2, n))) * TICK
    x[:, 2] = 1
    meta = {"symbol": "T", "date": 20241201, "tick_size": TICK, "columns": list(CONTRACT_COLUMNS),
            "grid_ms": 100, "warmup_end_ts_us": 0, "gaps_us": [list(g) for g in gaps]}
    return FeatureDay(None, meta, x)


def fills(ts, px, side="buy", source="trade"):
    return pd.DataFrame({"local_ts_us": ts, "px_ticks": px, "side": side, "source": source})


def test_features_are_known_before_the_fill_and_label_is_after():
    day = make_day()
    t = 50 * STEP + 30_000  # rows are stamped (i + 1) * STEP
    mid = day.col("mid") / TICK
    r = fq.fill_table(day, fills([t], [19_990.0]), 10).iloc[0]
    assert r["obi_1"] == day.col("obi_1")[47]  # last row at or before t - 200 ms: stamped 48 * STEP
    assert r["dist_bp"] == pytest.approx((mid[47] - 19_990) / 19_990 * 1e4)
    assert r["y"] == pytest.approx((mid[150] - 19_990) / 19_990 * 1e4 - 2)  # first row at or after t + 10 s
    # Rows after t - 200 ms, the label aside, do not matter.
    day.data[48:, 3:] = 99.0
    r2 = fq.fill_table(day, fills([t], [19_990.0]), 10).iloc[0]
    pd.testing.assert_series_equal(r, r2)


def test_sides_are_mirrored():
    day = make_day()
    t = [50 * STEP]
    b = fq.fill_table(day, fills(t, [20_000.0]), 10).iloc[0]
    a = fq.fill_table(day, fills(t, [20_000.0], "sell"), 10).iloc[0]
    for c in FULL_FEATURES:
        assert a[c] == (-b[c] if c in fq.SIGNED else b[c])
    assert a["dist_bp"] == -b["dist_bp"] and a["y"] + 2 == pytest.approx(-(b["y"] + 2))
    assert {"obi_10", "ofi_5s", "tfi_30s", "ret_30s", "microprice_minus_mid_ticks"} <= fq.SIGNED
    assert not {"rv_ewma", "spread_ticks", "trade_vol_1s", "tod_sin"} & fq.SIGNED


def test_fills_without_a_label_are_dropped():
    day = make_day(1000, gaps=[(400 * STEP, 410 * STEP)])
    t = np.array([1 * STEP, 100 * STEP, 350 * STEP, 405 * STEP, 412 * STEP, 500 * STEP, 950 * STEP])
    got = fq.fill_table(day, fills(t, 20_000.0), 10)["ts"].tolist()
    assert got == [100 * STEP, 500 * STEP]  # too early, gap in the horizon, in the gap, gap in the lag, day end
    assert len(fq.fill_table(day, fills(t, 20_000.0, source="liquidation"), 10)) == 0


def train_set(n=6000):
    rng = np.random.default_rng(1)
    d = pd.DataFrame(rng.normal(size=(n, len(fq.FEATURES))), columns=list(fq.FEATURES))
    d["y"] = 2 * d["obi_1"] + rng.normal(size=n)
    d["width"], d["ts"] = np.where(np.arange(n) % 4, 1.0, 2.0), np.arange(n) * 10_000_000
    return d


def test_shuffled_model_learns_nothing_and_training_is_deterministic():
    d, test = train_set(), train_set().sample(frac=1, random_state=3)
    real = fq.predict(fq.train(d), test)
    assert np.corrcoef(real, test["obi_1"])[0, 1] > 0.9
    assert abs(np.corrcoef(fq.crossfit(d, 7), d["y"])[0, 1]) < 0.06
    assert np.array_equal(real, fq.predict(fq.train(d), test))
    assert np.corrcoef(fq.crossfit(d), d["y"])[0, 1] > 0.8


def test_gate_band_is_centred_on_the_quantile():
    p = np.random.default_rng(0).normal(-3, 2, 50_000)
    g = fq.gate(p, 0.2, 0.5)
    assert g["hysteresis_bp"] == pytest.approx(1.0, abs=0.02)
    assert (p >= g["min_net_bp"] + g["hysteresis_bp"] / 2).mean() == pytest.approx(0.2, abs=1e-3)


def test_grid_prediction_matches_the_fill_prediction_at_the_nodes():
    day, m = make_day(), fq.train(train_set())
    g = fq.predict_grid(m, day)
    mid = day.col("mid") / TICK
    for side, sg, p in (("buy", 1, g.bid), ("sell", -1, g.ask)):
        px = mid[47] / (1 + sg * 2.0 / 1e4)  # 2 bp from the mid of row 47
        f = fq.fill_table(day, fills([48 * STEP + fq.LAG_US], [px], side), 10)
        assert f["dist_bp"].iloc[0] == pytest.approx(2.0)
        f["dist_bp"] = 2.0
        assert p[47, fq.DIST_BP.index(2.0)] == pytest.approx(fq.predict(m, f)[0], abs=1e-5)


def test_interpolate():
    v = np.array([[0.0, 10.0, 40.0]] * 5)
    np.testing.assert_allclose(fq.interpolate([0, 1, 4], v, np.array([-1, 0.5, 1, 2, 9.0])), [0, 5, 10, 20, 40])
