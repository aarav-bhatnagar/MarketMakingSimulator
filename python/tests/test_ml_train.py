import numpy as np
import pytest

from mmml.ml.featio import load_day
from mmml.ml.metrics import signal_metrics
from mmml.ml.synthetic import make_day, synthetic_dates, write_day
from mmml.ml.train import TrainConfig, concat_xy, day_xy, fit_fold, tune_on_dev

H = 1_000_000
FAST_GRID = ({"num_leaves": 7, "min_data_in_leaf": 200, "learning_rate": 0.1, "lambda_l2": 1.0},
             {"num_leaves": 15, "min_data_in_leaf": 200, "learning_rate": 0.1, "lambda_l2": 1.0})


@pytest.fixture(scope="module")
def days(tmp_path_factory):
    d = tmp_path_factory.mktemp("feat")
    return [load_day(write_day(d, *make_day("BTCUSDT", dt, n_rows=4000))) for dt in synthetic_dates(6)]


def _fold(days, cfg):
    tr = concat_xy([day_xy(d, H, cfg.features) for d in days[:4]], cfg.train_stride)
    va = day_xy(days[4], H, cfg.features)
    te = day_xy(days[5], H, cfg.features)
    dev_tr = concat_xy([day_xy(d, H, cfg.features) for d in days[:3]], cfg.train_stride)
    hp, log = tune_on_dev([(dev_tr, day_xy(days[3], H, cfg.features))], cfg, overlap_rows=10)
    model, _ = fit_fold(tr, va, cfg, hp)
    return model, log, signal_metrics(model.predict(te.X), te.y, overlap_rows=10)


def cfg(**kw):
    return TrainConfig(lgbm_grid=FAST_GRID, max_rounds=300, early_stopping_rounds=30, num_threads=2, **kw)


@pytest.mark.parametrize("model,objective,fs", [("lgbm", "l2", "full"), ("lgbm", "huber", "full"),
                                                ("lgbm", "l2", "obi"), ("ridge", "l2", "full"),
                                                ("ridge", "l2", "obi")])
def test_planted_signal_is_recovered(days, model, objective, fs):
    m, log, test = _fold(days, cfg(model=model, objective=objective, feature_set=fs))
    assert test["ic"] > 0.3, test
    assert test["r2_oos"] > 0.05 and test["hit_rate"] > 0.6
    assert test["ic_se_hac"] > test["ic_se_iid"]  # overlapping labels inflate the SE
    assert sum(r["selected"] for r in log) == 1
    if model == "lgbm":
        assert m.params["deterministic"] is True and m.params["device_type"] == "cpu"
        assert m.params["force_col_wise"] is True
        assert m.params["bagging_seed"] == m.params["feature_fraction_seed"] == 42
        assert m.params["num_threads"] == 2 and m.params["seed"] == 42
        if objective == "huber":
            assert m.params["objective"] == "huber" and m.params["alpha"] > 0


@pytest.mark.parametrize("model", ["lgbm", "ridge"])
def test_shuffled_label_control_has_no_skill(days, model):
    # One permutation still gives every feature a random weight, obi_1 included, so a single IC
    # scatters well beyond its own standard error. The average over permutations must be zero.
    ics = [_fold(days, cfg(model=model, control="shuffle", seed=k))[2]["ic"] or 0.0
           for k in range(40 if model == "ridge" else 3)]
    assert abs(np.mean(ics)) < max(0.05 if model == "lgbm" else 0, 3 * np.std(ics, ddof=1) / np.sqrt(len(ics))), ics
    if model == "ridge":
        assert _fold(days, cfg(model=model))[2]["ic"] > 3 * np.std(ics)  # the real labels do have skill


def test_ridge_scaler_and_winsor_fitted_on_training_only(days):
    c = cfg(model="ridge")
    tr = concat_xy([day_xy(d, H, c.features) for d in days[:4]])
    va = day_xy(days[4], H, c.features)
    m1, _ = fit_fold(tr, va, c, {"alpha": 1.0})
    va2 = day_xy(days[4], H, c.features)
    va2.X = va2.X * 1000 + 5  # wildly different validation data must not move the scaler
    m2, _ = fit_fold(tr, va2, c, {"alpha": 1.0})
    assert m1.fingerprint() == m2.fingerprint()
    x = tr.X.astype(np.float64)
    np.testing.assert_allclose(m1.ridge["hi"], np.nanquantile(x, 0.999, axis=0), rtol=1e-6)


def test_ic_hac_se_on_iid_data_matches_iid_se():
    from mmml.ml.metrics import ic_standard_errors
    rng = np.random.default_rng(3)
    a = rng.standard_normal(20000)
    b = 0.1 * a + rng.standard_normal(20000)
    se = ic_standard_errors(a, b, overlap_rows=1)
    assert se["ic_se_hac"] == pytest.approx(se["ic_se_iid"], rel=0.15)
    assert se["ic_se_iid"] == pytest.approx(1 / np.sqrt(20000), rel=0.1)
    # MA(9) overlap (sum of 10 iid shocks) -> HAC SE ~ sqrt(10)x larger than iid
    e = rng.standard_normal(20009)
    y = np.convolve(e, np.ones(10), "valid")
    x = np.convolve(rng.standard_normal(20009), np.ones(10), "valid")
    se2 = ic_standard_errors(x, y, overlap_rows=10)
    assert 2.0 < se2["ic_se_hac"] / se2["ic_se_iid"] < 4.5
    assert se2["ic_se_block"] > 1.5 * se2["ic_se_iid"]


def test_metrics_basic():
    y = np.array([0.0, 1.0, -1.0, 2.0, -2.0, 0.0])
    m = signal_metrics(y, y)
    assert m["ic"] == pytest.approx(1.0) and m["r2_oos"] == 1.0 and m["hit_rate"] == 1.0
    assert m["n_hit"] == 4 and m["frac_y_zero"] == pytest.approx(1 / 3)
    m = signal_metrics(-y, y)
    assert m["ic"] == pytest.approx(-1.0) and m["hit_rate"] == 0.0
    m = signal_metrics(np.zeros(6), y)
    assert m["ic"] is None and m["r2_oos"] == 0.0 and m["hit_rate"] is None


def test_bad_config_rejected():
    for kw in ({"model": "xgb"}, {"objective": "l1"}, {"feature_set": "x"}, {"control": "x"}, {"train_stride": 0}):
        with pytest.raises(ValueError):
            TrainConfig(**kw)
