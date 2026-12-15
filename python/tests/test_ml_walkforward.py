import json

import numpy as np
import pytest

from mmml.data.evt import read_sig
from mmml.ml.featio import load_day
from mmml.ml.predict import signal_rows
from mmml.ml.splits import TestDayReused, walk_forward_folds
from mmml.ml.synthetic import make_day, synthetic_dates, write_day
from mmml.ml.train import FrozenModel, TrainConfig
from mmml.ml.walkforward import main, run_walkforward

GRID = ({"num_leaves": 7, "min_data_in_leaf": 200, "learning_rate": 0.1, "lambda_l2": 1.0},
        {"num_leaves": 15, "min_data_in_leaf": 200, "learning_rate": 0.1, "lambda_l2": 1.0})
DATES = synthetic_dates(7)  # 4 dev days + 3 folds


def _write(d, perturb_from=None):
    for sym in ("BTCUSDT", "ETHUSDT"):
        for k, dt in enumerate(DATES):
            arr, meta = make_day(sym, dt, n_rows=3000, gaps_rows=((1500, 1520),))
            if perturb_from is not None and k >= perturb_from:
                arr[:, 1:] = arr[:, 1:] * 1.7 + 3.0  # scramble mid and all features
            write_day(d, arr, meta)
    return d


@pytest.fixture(scope="module")
def feat(tmp_path_factory):
    return _write(tmp_path_factory.mktemp("feat"))


def _run(feat, tmp, exp, symbols=("BTCUSDT",), **kw):
    cfg = TrainConfig(lgbm_grid=GRID, max_rounds=200, early_stopping_rounds=20, num_threads=2,
                      **{k: kw.pop(k) for k in list(kw) if k in ("model", "feature_set", "control")})
    return run_walkforward(list(symbols), "1s", cfg, exp, feat, tmp / "runs", tmp / "test_ledger.jsonl",
                           prereg_path=None, log=lambda *_: None, **kw)


def test_run_dir_contents_and_unshifted_sig(feat, tmp_path):
    rd = _run(feat, tmp_path, "e2e", tradable_latency_us=1000)
    for f in ("config.json", "git.json", "inputs.json", "dev_tuning.json", "metrics.json"):
        assert (rd / f).exists(), f
    cfgj = json.loads((rd / "config.json").read_text())
    assert cfgj["dev_days"]["BTCUSDT"] == DATES[:4]
    assert all("sha256_head_tail_1mb" in v for v in json.loads((rd / "inputs.json").read_text()).values())
    tun = json.loads((rd / "dev_tuning.json").read_text())
    assert sum(r["selected"] for r in tun["log"]) == 1
    ledger = [json.loads(x) for x in (tmp_path / "test_ledger.jsonl").read_text().splitlines()]
    assert [e["day"] for e in ledger] == DATES[4:]  # each test day once, dev days never
    folds = walk_forward_folds(DATES)
    hps = set()
    for f in folds:
        rec = json.loads((rd / "folds" / f"BTCUSDT_{f.test_date}.json").read_text())
        hps.add(json.dumps(rec["hparams"], sort_keys=True))
        assert rec["train_dates"] == list(f.train_dates) and rec["val_date"] == f.val_date
        assert rec["test_metrics"]["ic"] > 0.3 and rec["test_metrics"]["ic_se_hac"] > 0
        assert rec["test_metrics"]["ic_tradable"] is not None
        model = FrozenModel("lgbm", tuple(rec["params"] and TrainConfig().features), rec["params"], 1e4,
                            booster_str=(rd / "models" / f"BTCUSDT_{f.test_date}.txt").read_text(),
                            best_iteration=rec["fit"]["best_iteration"])
        for role, date in (("val", f.val_date), ("test", f.test_date)):
            day = load_day(feat / f"BTCUSDT_{date}.npy")
            hdr, sig = read_sig(rd / "sig" / "BTCUSDT" / f"fold_{f.test_date}" / f"BTCUSDT_{date}.{role}.sig")
            rows = signal_rows(day)
            assert hdr.date == date and hdr.symbol == "BTCUSDT"
            np.testing.assert_array_equal(sig["ts_us"], day.ts_us[rows])  # timestamp = sample ts, no shift
            assert not np.any((day.ts_us[rows] > day.gaps[0, 0]) & (day.ts_us[rows] < day.gaps[0, 1]))
            # no refit: val and test predictions come from the same saved model
            np.testing.assert_array_equal(sig["value"], model.predict(day.matrix(model.features, rows))
                                          .astype(np.float32))
    assert len(hps) == 1  # hyperparameters fixed globally on dev days


def test_double_evaluation_raises_and_rerun_reason_is_logged(feat, tmp_path):
    _run(feat, tmp_path, "dup")
    n_runs = len(list((tmp_path / "runs").iterdir()))
    with pytest.raises(TestDayReused):
        _run(feat, tmp_path, "dup")
    assert len(list((tmp_path / "runs").iterdir())) == n_runs  # failed fast, no orphan run dir
    _run(feat, tmp_path, "dup", rerun_reason="unit test rerun")
    lines = [json.loads(x) for x in (tmp_path / "test_ledger.jsonl").read_text().splitlines()]
    assert len(lines) == 6 and all(e["rerun_reason"] == "unit test rerun" for e in lines[3:])


def test_deterministic_byte_identical_outputs(feat, tmp_path):
    a, b = _run(feat, tmp_path, "detA"), _run(feat, tmp_path, "detB")
    sa = sorted(p.relative_to(a) for p in (a / "sig").rglob("*.sig"))
    assert sa and sa == sorted(p.relative_to(b) for p in (b / "sig").rglob("*.sig"))
    for p in sa:
        assert (a / p).read_bytes() == (b / p).read_bytes()
    for p in (a / "models").iterdir():
        assert p.read_bytes() == (b / "models" / p.name).read_bytes()


def test_future_days_cannot_influence_earlier_folds(feat, tmp_path):
    # Scramble d_6 and d_7. Folds with test d_5 and d_6 train on d_1..d_4, validate on d_4/d_5,
    # so their models must be byte-identical; the fold validating on d_6 may change.
    feat2 = _write(tmp_path / "feat2", perturb_from=5)
    a, b = _run(feat, tmp_path, "leakA"), _run(feat2, tmp_path, "leakB")
    for d in DATES[4:6]:
        assert (a / "models" / f"BTCUSDT_{d}.txt").read_bytes() == (b / "models" / f"BTCUSDT_{d}.txt").read_bytes()
    assert (a / "models" / f"BTCUSDT_{DATES[6]}.txt").read_bytes() != (b / "models" /
                                                                        f"BTCUSDT_{DATES[6]}.txt").read_bytes()


def test_shuffle_control_pooled_ridge_and_cli(feat, tmp_path):
    rd = _run(feat, tmp_path, "shuf", control="shuffle")
    m = json.loads((rd / "metrics.json").read_text())
    c = m["concatenated_test"]["BTCUSDT"]
    assert c["ic"] is None or abs(c["ic"]) < 3 * c["ic_se_hac"], c  # no skill beyond overlap-robust noise
    rd = _run(feat, tmp_path, "pool", symbols=("BTCUSDT", "ETHUSDT"), pool=True, model="ridge", feature_set="obi")
    m = json.loads((rd / "metrics.json").read_text())
    assert m["summary"]["ETHUSDT"]["mean_ic"] > 0.2 and (rd / "models" / f"POOLED_{DATES[4]}.json").exists()
    assert main(["--symbols", "ETHUSDT", "--model", "ridge", "--exp-id", "cli", "--feature-dir", str(feat),
                 "--runs-dir", str(tmp_path / "runs"), "--ledger", str(tmp_path / "test_ledger.jsonl"),
                 "--prereg", str(tmp_path / "none.json")]) == 0


def test_the_real_ledger_needs_a_prereg(feat, tmp_path):
    from mmml.ml.rundir import DEFAULT_LEDGER
    with pytest.raises(SystemExit, match="pre-registration"):
        run_walkforward(["BTCUSDT"], "1s", TrainConfig(), "x", feat, tmp_path / "runs", DEFAULT_LEDGER,
                        prereg_path=tmp_path / "none.json", log=lambda *_: None)
    assert not (tmp_path / "runs").exists()


def test_dev_runs_ignore_the_prereg_and_use_the_dev_ledger(feat, tmp_path, monkeypatch):
    from mmml.ml import walkforward as wf
    from mmml.ml.splits import DEV_DATES
    dev, test = tmp_path / "dev_ledger.jsonl", tmp_path / "test_ledger.jsonl"
    monkeypatch.setattr(wf, "DEFAULT_DEV_LEDGER", dev)
    monkeypatch.setattr(wf, "DEFAULT_LEDGER", test)
    days = tmp_path / "dev"
    for d in DEV_DATES:
        write_day(days, *make_day("BTCUSDT", d, n_rows=1500))
    prereg = tmp_path / "FAKE_prereg.json"
    cfg = TrainConfig(model="ridge", feature_set="obi")

    def run(exp, feature_dir=days, **kw):
        return run_walkforward(["BTCUSDT"], "1s", cfg, exp, feature_dir, tmp_path / "runs", min_test_index=4,
                               prereg_path=prereg, log=lambda *_: None, **kw)

    run("before")
    prereg.write_text("{}")  # would be refused for a test day
    rd = run("after")
    lines = [json.loads(x) for x in dev.read_text().splitlines()]
    assert [(e["exp_id"], e["day"], e["prereg_sha256"]) for e in lines] == [("before", 20250301, None),
                                                                            ("after", 20250301, None)]
    assert json.loads((rd / "config.json").read_text())["prereg"] is None
    with pytest.raises(SystemExit, match="test ledger"):
        run("x", ledger_path=test)
    write_day(days, *make_day("BTCUSDT", 20250401, n_rows=1500))
    with pytest.raises(SystemExit, match="both dev days and test days"):
        run("x")
    with pytest.raises(SystemExit, match="dev ledger"):
        run("x", feature_dir=feat, ledger_path=dev)
    with pytest.raises(ValueError, match="frozen"):  # test days: the prereg must be valid
        run("x", feature_dir=feat)
    assert not test.exists() and len(dev.read_text().splitlines()) == 2
