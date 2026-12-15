import json
import re

import numpy as np
import pytest

from mmml.data.evt import read_sig
from mmml.ml.featio import load_day
from mmml.ml.predict import signal_rows
from mmml.ml.splits import DEV_DATES, TestDayReused, walk_forward_folds
from mmml.ml.synthetic import make_day, synthetic_dates, write_day
from mmml.ml.train import FrozenModel, TrainConfig
from mmml.ml.walkforward import main, run_walkforward
from prereg_example import fake_prereg

GRID = ({"num_leaves": 7, "min_data_in_leaf": 200, "learning_rate": 0.1, "lambda_l2": 1.0},
        {"num_leaves": 15, "min_data_in_leaf": 200, "learning_rate": 0.1, "lambda_l2": 1.0})
DATES = synthetic_dates(7)  # 4 dev days + 3 folds
TEST_DAYS = [20250401, 20250501]
RIDGE = TrainConfig(model="ridge", feature_set="obi")


def _write(d, perturb_from=None):
    for sym in ("SYNBTC", "SYNETH"):
        for k, dt in enumerate(DATES):
            arr, meta = make_day(sym, dt, n_rows=3000, gaps_rows=((1500, 1520),))
            if perturb_from is not None and k >= perturb_from:
                arr[:, 1:] = arr[:, 1:] * 1.7 + 3.0  # scramble mid and all features
            write_day(d, arr, meta)
    return d


@pytest.fixture(scope="module")
def feat(tmp_path_factory):
    return _write(tmp_path_factory.mktemp("feat"))


def _run(feat, tmp, exp, symbols=("SYNBTC",), **kw):
    cfg = TrainConfig(lgbm_grid=GRID, max_rounds=200, early_stopping_rounds=20, num_threads=2,
                      **{k: kw.pop(k) for k in list(kw) if k in ("model", "feature_set", "control")})
    return run_walkforward(list(symbols), "1s", cfg, exp, feat, tmp / "runs", tmp / "test_ledger.jsonl",
                           prereg_path=None, log=lambda *_: None, **kw)


def test_run_dir_contents_and_unshifted_sig(feat, tmp_path):
    rd = _run(feat, tmp_path, "e2e", tradable_latency_us=1000)
    for f in ("config.json", "git.json", "inputs.json", "dev_tuning.json", "metrics.json"):
        assert (rd / f).exists(), f
    cfgj = json.loads((rd / "config.json").read_text())
    assert cfgj["dev_days"]["SYNBTC"] == DATES[:4]
    assert all("blake2b" in v for v in json.loads((rd / "inputs.json").read_text()).values())
    tun = json.loads((rd / "dev_tuning.json").read_text())
    assert sum(r["selected"] for r in tun["log"]) == 1
    ledger = [json.loads(x) for x in (tmp_path / "test_ledger.jsonl").read_text().splitlines()]
    assert [e["day"] for e in ledger] == DATES[4:]  # each test day once, dev days never
    folds = walk_forward_folds(DATES)
    hps = set()
    for f in folds:
        rec = json.loads((rd / "folds" / f"SYNBTC_{f.test_date}.json").read_text())
        hps.add(json.dumps(rec["hparams"], sort_keys=True))
        assert rec["train_dates"] == list(f.train_dates) and rec["val_date"] == f.val_date
        assert rec["test_metrics"]["ic"] > 0.3 and rec["test_metrics"]["ic_se_hac"] > 0
        assert rec["test_metrics"]["ic_tradable"] is not None
        model = FrozenModel("lgbm", tuple(rec["params"] and TrainConfig().features), rec["params"], 1e4,
                            booster_str=(rd / "models" / f"SYNBTC_{f.test_date}.txt").read_text(),
                            best_iteration=rec["fit"]["best_iteration"])
        for role, date in (("val", f.val_date), ("test", f.test_date)):
            day = load_day(feat / f"SYNBTC_{date}.npy")
            hdr, sig = read_sig(rd / "sig" / "SYNBTC" / f"fold_{f.test_date}" / f"SYNBTC_{date}.{role}.sig")
            rows = signal_rows(day)
            assert hdr.date == date and hdr.symbol == "SYNBTC"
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
        assert (a / "models" / f"SYNBTC_{d}.txt").read_bytes() == (b / "models" / f"SYNBTC_{d}.txt").read_bytes()
    assert (a / "models" / f"SYNBTC_{DATES[6]}.txt").read_bytes() != (b / "models" /
                                                                        f"SYNBTC_{DATES[6]}.txt").read_bytes()


def test_shuffle_control_pooled_ridge_and_cli(feat, tmp_path):
    rd = _run(feat, tmp_path, "shuf", control="shuffle")
    m = json.loads((rd / "metrics.json").read_text())
    c = m["concatenated_test"]["SYNBTC"]
    assert c["ic"] is None or abs(c["ic"]) < 3 * c["ic_se_hac"], c  # no skill beyond overlap-robust noise
    rd = _run(feat, tmp_path, "pool", symbols=("SYNBTC", "SYNETH"), pool=True, model="ridge", feature_set="obi")
    m = json.loads((rd / "metrics.json").read_text())
    assert m["summary"]["SYNETH"]["mean_ic"] > 0.2 and (rd / "models" / f"POOLED_{DATES[4]}.json").exists()
    assert main(["--symbols", "SYNETH", "--model", "ridge", "--exp-id", "cli", "--feature-dir", str(feat),
                 "--runs-dir", str(tmp_path / "runs"), "--ledger", str(tmp_path / "test_ledger.jsonl"),
                 "--prereg", str(tmp_path / "none.json")]) == 0


def test_synthetic_runs_stay_out_of_the_real_ledgers(feat, tmp_path, monkeypatch):
    from mmml.ml import walkforward as wf
    cfg = TrainConfig(model="ridge")

    def run(**kw):
        return run_walkforward(["SYNBTC"], "1s", cfg, "x", feat, tmp_path / "runs", log=lambda *_: None, **kw)

    for ledger in (None, wf.DEFAULT_LEDGER, wf.DEFAULT_DEV_LEDGER):
        with pytest.raises(SystemExit, match="ledger"):
            run(ledger_path=ledger)
    # A recorded file under a synthetic name.
    d = tmp_path / "fake"
    for k, day in enumerate(DATES):
        arr, meta = make_day("SYNBTC", day, n_rows=400)
        write_day(d, arr, meta | ({"featdump_version": 1} if k == 5 else {}))
    with pytest.raises(SystemExit, match="not a generated file"):
        run_walkforward(["SYNBTC"], "1s", cfg, "x", d, tmp_path / "runs", tmp_path / "l.jsonl", log=lambda *_: None)
    assert not (tmp_path / "runs").exists()


@pytest.fixture()
def study(tmp_path, monkeypatch):
    """A stand-in for the real study: generated files named as BTCUSDT, with its own "official" ledgers."""
    from mmml.ml import rundir
    from mmml.ml import walkforward as wf
    monkeypatch.setattr(wf, "DEFAULT_DEV_LEDGER", tmp_path / "dev_ledger.jsonl")
    monkeypatch.setattr(wf, "DEFAULT_LEDGER", tmp_path / "test_ledger.jsonl")
    monkeypatch.setattr(rundir, "DEFAULT_LEDGER", wf.DEFAULT_LEDGER)  # read by sigio.require_signal
    monkeypatch.setattr(wf, "_check_checkout", lambda git: None)
    for d in (*DEV_DATES, *TEST_DAYS):
        write_day(tmp_path / "days", *make_day("BTCUSDT", d, n_rows=1500))
    pre = fake_prereg({"BTCUSDT": TEST_DAYS})
    pre["model"] = {k: v for k, v in wf.run_spec(RIDGE, {"alpha": 1.0}, 0, False).items() if k != "horizon_us"}
    pre["ablations"]["h5s"] = {"selection": "h5s", "horizon_us": 5_000_000}
    (tmp_path / "FAKE_prereg.json").write_text(json.dumps(pre))

    def run(exp_id=None, cfg=RIDGE, horizon="1s", days=tmp_path / "days", log=lambda *_: None, **kw):
        kw.setdefault("prereg_path", tmp_path / "FAKE_prereg.json")
        return run_walkforward(["BTCUSDT"], horizon, cfg, exp_id, days, tmp_path / "runs", log=log, **kw)

    run.pre, run.tmp, run.test, run.dev = pre, tmp_path, wf.DEFAULT_LEDGER, wf.DEFAULT_DEV_LEDGER
    return run


def test_test_days_need_the_registered_model(study, tmp_path):
    from dataclasses import replace
    for kw, text in (({"prereg_path": tmp_path / "none.json"}, "frozen pre-registration"),
                     ({"ledger_path": tmp_path / "other.jsonl"}, "official ledger"),
                     ({"ledger_path": study.dev}, "dev ledger"),
                     ({"exp_id": "my-name"}, "experiment ID of this model configuration is sig-"),
                     ({"horizon": "5s"}, "horizon_us"),
                     ({"cfg": replace(RIDGE, model="lgbm")}, "model: run has 'lgbm'"),
                     ({"cfg": replace(RIDGE, feature_set="full")}, "features"),
                     ({"cfg": replace(RIDGE, objective="huber")}, "objective"),
                     ({"cfg": replace(RIDGE, seed=43)}, "seed"),
                     ({"cfg": replace(RIDGE, control="shuffle")}, "control"),
                     ({"hparams": {"alpha": 2.0}}, "hparams"),
                     ({"pool": True}, "pool"),
                     ({"variant": "h5s"}, "horizon_us")):
        with pytest.raises(SystemExit, match=text):
            study(**kw)
    with pytest.raises(ValueError, match="not listed"):
        study(variant="nope")
    (tmp_path / "days" / f"BTCUSDT_{TEST_DAYS[0]}.npy").unlink()  # every later day would shift by one
    with pytest.raises(SystemExit, match="feature days differ.*20250401"):
        study()
    write_day(tmp_path / "days", *make_day("BTCUSDT", TEST_DAYS[0], n_rows=1500))
    (tmp_path / "days" / f"BTCUSDT_{DEV_DATES[0]}.npy").unlink()  # d5 would become a dev day
    with pytest.raises(ValueError, match="first four days must be the dev days"):
        study()
    assert not study.test.exists() and not (tmp_path / "other.jsonl").exists() and not (tmp_path / "runs").exists()


def test_test_day_metrics_wait_for_both_primary_arms(study):
    out = []
    rd = study(log=lambda m: out.append(str(m)))
    lines = [json.loads(x) for x in study.test.read_text().splitlines()]
    assert [(e["stage"], e["day"]) for e in lines] == [("signal", d) for d in TEST_DAYS]
    eid = {e["exp_id"] for e in lines}
    assert len(eid) == 1 and re.fullmatch("sig-[0-9a-f]{16}", *eid)

    def folds():
        return [json.loads((rd / "folds" / f"BTCUSDT_{d}.json").read_text()) for d in TEST_DAYS]

    def finish(day, strategy, ok=True):
        rec = {**lines[0], "stage": "result", "day": day, "strategy": strategy, "ablation": "primary", "arm": "as",
               "checks_ok": ok, "exp_id": f"sim-{strategy}"}
        with open(study.test, "a") as f:
            f.write(json.dumps(rec) + "\n")

    def shown():
        return [(f["val_metrics"] is not None, f["test_metrics"] is not None) for f in folds()]

    assert "IC" not in " ".join(out) and "withheld" in " ".join(out)
    assert shown() == [(True, False), (False, False)]  # fold 1 validates on d4; fold 2 on test day d5
    m = json.loads((rd / "metrics.json").read_text())
    assert m["withheld_test_days"] == {"BTCUSDT": TEST_DAYS} and m["per_fold"] == {"BTCUSDT": []}
    assert m["concatenated_test"]["BTCUSDT"] is None and m["summary"]["BTCUSDT"]["mean_ic"] is None

    finish(TEST_DAYS[0], "as")
    finish(TEST_DAYS[0], "as_ml", ok=False)
    main(["--score", str(rd)])
    assert shown() == [(True, False), (False, False)]
    finish(TEST_DAYS[0], "as_ml")
    main(["--score", str(rd)])
    assert shown() == [(True, True), (True, False)]
    m = json.loads((rd / "metrics.json").read_text())
    assert m["withheld_test_days"] == {"BTCUSDT": TEST_DAYS[1:]} and m["per_fold"]["BTCUSDT"][0]["ic"] > 0.1
    # The stored signal is what gets scored.
    sig = next((rd / "sig").rglob("*.test.sig"))
    sig.write_bytes(sig.read_bytes()[:-16])
    with pytest.raises(ValueError, match="differs from the file"):
        main(["--score", str(rd)])
    with pytest.raises(TestDayReused):
        study()


def _result(study, day, strategy, ablation="primary"):
    line = json.loads(study.test.read_text().splitlines()[0])
    with open(study.test, "a") as f:
        f.write(json.dumps({**line, "stage": "result", "day": day, "strategy": strategy, "ablation": ablation,
                            "arm": "as", "checks_ok": True, "exp_id": "sim-x"}) + "\n")


def test_an_ablations_metrics_wait_for_its_own_run(study):
    rd = study(variant="h5s", horizon="5s")
    assert {json.loads(x)["variant"] for x in study.test.read_text().splitlines()} == {"h5s"}
    for strategy, ablation, n in (("as", "primary", 0), ("as_ml", "primary", 0), ("as", "h5s", 0), ("as_ml", "h5s", 1)):
        _result(study, TEST_DAYS[0], strategy, ablation)
        main(["--score", str(rd)])
        assert len(json.loads((rd / "metrics.json").read_text())["per_fold"]["BTCUSDT"]) == n


def test_scoring_needs_the_signal_line_of_the_fold(study):
    from mmml.ml.splits import SignalNotLogged
    rd = study()
    text = study.test.read_text()
    for a, b in (('"variant": "primary"', '"variant": "h5s"'), (f'"day": {TEST_DAYS[0]}', '"day": 20250601')):
        study.test.write_text(text.replace(a, b))
        with pytest.raises(SignalNotLogged, match=str(TEST_DAYS[0])):
            main(["--score", str(rd)])


def test_the_test_ledger_alone_does_not_make_the_tree_dirty(tmp_path):
    import subprocess

    from mmml.ml.rundir import git_info

    def git(*a):
        subprocess.run(["git", "-C", str(tmp_path), "-c", "user.name=t", "-c", "user.email=t@example.invalid",
                        "-c", "commit.gpgsign=false", *a], check=True, capture_output=True)

    (tmp_path / "results").mkdir()
    ledger, other = tmp_path / "results/test_ledger.jsonl", tmp_path / "results/test_ledger.jsonl.bak"
    git("init", "-q")
    ledger.write_text("1")
    git("add", "-A")
    git("commit", "-qm", "x")
    ledger.write_text("2")
    assert git_info(tmp_path)["dirty"] is False
    other.write_text("2")
    assert git_info(tmp_path)["dirty"] is True


def test_val_loss_of_a_test_day_is_not_written(study):
    from dataclasses import replace

    from mmml.ml.walkforward import run_spec
    cfg = replace(RIDGE, model="lgbm", max_rounds=20, num_threads=2)
    hp = dict(GRID[0])
    pre = study.pre | {"model": {k: v for k, v in run_spec(cfg, hp, 0, False).items() if k != "horizon_us"}}
    (study.tmp / "p.json").write_text(json.dumps(pre))
    rd = study(cfg=cfg, prereg_path=study.tmp / "p.json")
    fit = [json.loads((rd / "folds" / f"BTCUSDT_{d}.json").read_text())["fit"] for d in TEST_DAYS]
    assert ["val_loss" in f for f in fit] == [True, False]  # validated on d4 (dev) and d5 (test day)


def test_official_runs_need_a_clean_main_checkout(tmp_path, monkeypatch):
    from mmml.ml import walkforward as wf
    monkeypatch.setattr(wf, "REPO_ROOT", tmp_path)
    (tmp_path / ".git").write_text("gitdir: elsewhere")
    with pytest.raises(SystemExit, match="linked worktree"):
        wf._check_checkout({"dirty": False})
    (tmp_path / ".git").unlink()
    (tmp_path / ".git").mkdir()
    wf._check_checkout({"dirty": False})
    for dirty in (True, None):
        with pytest.raises(SystemExit, match="not clean"):
            wf._check_checkout({"dirty": dirty})


def test_dev_runs_ignore_the_prereg_and_use_the_dev_ledger(study, tmp_path):
    days = tmp_path / "dev"
    for d in DEV_DATES:
        write_day(days, *make_day("BTCUSDT", d, n_rows=1500))
    kw = {"days": days, "min_test_index": 4, "hparams": None}
    study("before", prereg_path=tmp_path / "none.json", **kw)
    (tmp_path / "FAKE_prereg.json").write_text("{}")  # would be refused for a test day
    rd = study("after", **kw)
    lines = [json.loads(x) for x in study.dev.read_text().splitlines()]
    assert [(e["exp_id"], e["day"], e["prereg_sha256"]) for e in lines] == [("before", 20250301, None),
                                                                            ("after", 20250301, None)]
    assert json.loads((rd / "config.json").read_text())["prereg"] is None
    assert json.loads((rd / "folds" / "BTCUSDT_20250301.json").read_text())["test_metrics"]["ic"] is not None
    with pytest.raises(SystemExit, match="test ledger"):
        study("x", ledger_path=study.test, **kw)
    with pytest.raises(SystemExit, match="needs an exp_id"):
        study(**kw)
    with pytest.raises(ValueError, match="would tune on test days"):
        study("x", min_test_index=6)  # d5 would be used for tuning
    with pytest.raises(SystemExit, match="both dev days and test days"):
        study("x", min_test_index=4)
    with pytest.raises(ValueError, match="frozen"):  # test days: the prereg must be valid
        study()
    assert not study.test.exists() and len(study.dev.read_text().splitlines()) == 2
