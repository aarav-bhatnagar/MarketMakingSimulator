"""The evaluation driver, end to end with the real mmsim and walkforward on synthetic days in a
throwaway git repository with a copy of the package, so that its ledger is the official one there. The
pre-registration is FAKE, and nothing touches this repository. The days are generated but carry the
symbol BTCUSDT: only that has development days, and the guard is under test too.

These tests need the pre-registration with ``model``, ``claim`` and ``dev_trials`` and
``walkforward --ablation`` (branch worktree-agent-a289de9802324170d)."""

import json
import os
import shutil
import signal
import stat
import subprocess
import sys
import time
from collections import Counter
from pathlib import Path

import pytest

from mmml import prereg, report, wf_adapter
from mmml import run_walkforward as rw
from mmml.data.evt import write_evt
from mmml.ml.featio import FEATURE_SETS
from mmml.ml.splits import DEV_DATES
from mmml.ml.synthetic import _day_start_us, make_day, write_day
from mmml.synth_market import DAY0_US, LOT, TICK, generate

pytestmark = pytest.mark.skipif(not hasattr(prereg, "model_exp_id"), reason="needs the pre-registration with a model configuration")

REPO = Path(__file__).resolve().parents[2]
EXE = REPO / "bin" / "release" / "mmsim.exe"
SYM, TEST_DAYS, MINUTES = "BTCUSDT", [20250401, 20250501, 20250601], 6


def point(width, alpha=0, beta=0):
    return {"gamma_bp": 0.1, "requote_bps": 0, "extra_half_spread_bps": width, "alpha": alpha, "beta": beta}


def fake_prereg():
    from prereg_example import fake_prereg as example
    grid = [point(0), point(0.2)]
    pre = example({SYM: TEST_DAYS}, grids={"as": grid, "as_ml": [point(0, 1, 0.5), point(0.2, 1)]}, horizon_us=2_000_000,
                  min_fills_per_day=3, sim_seeds=[1],
                  ablations={"free": {"config": {"exec": {"maker_bps": 0}}},
                             "obi": {"selection": "obi", "model": {"features": list(FEATURE_SETS["obi"])}},
                             "skew": {"selection": "skew", "grids": {"as": grid, "as_ml": [point(0, 0, 1), point(0.2, 0, 1)]}}})
    pre["model"] |= {"features": list(FEATURE_SETS["full"]), "max_rounds": 5, "num_threads": 2,
                     "hparams": {"num_leaves": 4, "min_data_in_leaf": 50, "learning_rate": 0.2}}
    pre["primary_config"]["warmup_min"] = 1
    assert "max_extra_bps" not in pre["primary_config"]["fill_matched"]  # left out, as in the study's own file
    return pre


def git(root, *args):
    subprocess.run(["git", "-C", str(root), "-c", "user.name=test", "-c", "user.email=test@example.invalid",
                    "-c", "commit.gpgsign=false", *args], check=True, capture_output=True)


@pytest.fixture
def root(tmp_path_factory):
    if not EXE.exists():
        pytest.skip("needs bin/release/mmsim.exe (.\\build.bat release)")
    r = tmp_path_factory.mktemp("wf") / "repo"
    (r / "configs").mkdir(parents=True)
    (r / "bin" / "release").mkdir(parents=True)
    (r / "results").mkdir()
    shutil.copy2(EXE, r / "bin" / "release" / "mmsim.exe")
    shutil.copytree(REPO / "python" / "mmml", r / "python" / "mmml", ignore=shutil.ignore_patterns("__pycache__"))
    (r / "configs" / "prereg.json").write_text(json.dumps(fake_prereg()))
    (r / ".gitignore").write_text("__pycache__/\ndata/\nbin/\nresults/*\n!results/test_ledger.jsonl\n")
    for n, day in enumerate([*DEV_DATES, *TEST_DAYS]):
        write_day(r / "data" / "features", *make_day(SYM, day, n_rows=MINUTES * 600, warmup_rows=300))
        if day >= max(DEV_DATES):
            ev = generate(seed=n, minutes=MINUTES)
            for c in ("local_ts_us", "exch_ts_us"):
                ev[c] += _day_start_us(day) - DAY0_US
            write_evt(r / "data" / "bin" / f"{SYM}_{day}.evt", ev, day, SYM, TICK, LOT)
    git(r, "init", "-q")
    git(r, "add", "-A")
    git(r, "commit", "-qm", "fake")
    yield r
    for p in (r / ".git").rglob("*"):  # git objects are read-only
        os.chmod(p, stat.S_IWRITE | stat.S_IREAD)


def options(root, **kw):
    return rw.Options(root=root, headroom_gb=0.2, memory_wait_min=1, max_workers=3, **kw)


def ledger(root):
    p = root / "results" / "test_ledger.jsonl"
    return [json.loads(x) for x in p.read_text().splitlines()] if p.exists() else []


def uses(root):
    """How often each test run was simulated."""
    return Counter((e["day"], e["ablation"], e["strategy"], e["arm"]) for e in ledger(root)
                   if e["stage"] == "simulate" and e["sim_index"] == 0)


def test_stops_and_continues_without_repeating_a_test_run(root, monkeypatch, capsys):
    run_dirs = lambda: list((root / "results" / "runs").glob("*_walkforward*"))  # noqa: E731
    # 1. A dirty tree: refused before anything is written.
    (root / "stray.txt").write_text("x")
    assert rw.execute(options(root)) == 3
    assert "not clean" in capsys.readouterr().out and not run_dirs() and not ledger(root)
    (root / "stray.txt").unlink()

    # 2. Ctrl-C during the validation grid of the first fold.
    start, n = rw.Evaluation.start, []

    def interrupted_start(self, cmd, log):
        n.append(1)
        if len(n) == 7:  # training and wrapping for 2 models, then the grid
            raise KeyboardInterrupt
        return start(self, cmd, log)
    monkeypatch.setattr(rw.Evaluation, "start", interrupted_start)
    assert rw.execute(options(root)) == 3
    monkeypatch.undo()
    assert "interrupted" in capsys.readouterr().out and not uses(root)

    # 3. The driver is killed as soon as a test day is in use. The mmsim runs go on by themselves.
    code = f"import os; print(os.getpid(), flush=True); from mmml import run_walkforward as rw; raise SystemExit(rw.execute(rw.Options(root={str(root)!r}, headroom_gb=0.2, max_workers=3)))"
    p = subprocess.Popen([sys.executable, "-c", code], env=wf_adapter.child_env(root), stdout=subprocess.PIPE, text=True)
    pid = int(p.stdout.readline())  # not p.pid: in a Windows venv that is only a launcher
    t0 = time.time()
    while not uses(root):
        assert p.poll() is None and time.time() - t0 < 120
        time.sleep(0.02)
    os.kill(pid, signal.SIGTERM)
    p.wait()

    # 4. The same command finishes the evaluation, in the same run directory.
    assert rw.execute(options(root)) == 0, capsys.readouterr().out
    (d,) = run_dirs()
    u = uses(root)
    per_day = [("primary", "as", "as"), ("primary", "as_ml", "as"), ("primary", "as", "flat"), ("primary", "as", "fill_matched"),
               ("free", "as", "as"), ("free", "as_ml", "as"), ("obi", "as_ml", "as"), ("skew", "as_ml", "as")]
    fin = json.loads((d / "finished.json").read_text())
    skipped = {(r["test_day"], r["variant"], r["strategy"], r["arm"]) for r in fin["records"] if not r["run"]}
    assert set(u) | skipped == {(day, *x) for day in TEST_DAYS for x in per_day}
    assert set(u.values()) == {1}
    lines = ledger(root)
    assert all(e["rerun_reason"] is None for e in lines if e["stage"] != "validation")
    predicted = Counter((e["exp_id"], e["day"]) for e in lines if e["stage"] == "signal")
    assert len(predicted) == 2 * len(TEST_DAYS) and set(predicted.values()) == {1}

    # No day is tuned on before its own test runs are finished, and the first fold used a dev day.
    for i, e in enumerate(lines):
        if e["stage"] == "validation":
            assert e["day"] in TEST_DAYS[:-1]
            before = {(x["ablation"], x["strategy"], x["arm"]) for x in lines[:i] if x["stage"] == "result" and x["day"] == e["day"]}
            assert {("primary", "as", "as"), ("primary", "as_ml", "as"), (e["ablation"], e["strategy"], "as")} <= before
    sel = [json.loads(p.read_text()) for p in sorted((d / "selections").glob("*_primary.json"))]
    assert [s["val_day"] for s in sel] == [max(DEV_DATES), *TEST_DAYS[:-1]]
    assert all(s["signal"]["horizon_us"] == 2_000_000 for s in sel)

    # 5. Run again: nothing happens.
    assert rw.execute(options(root)) == 0
    assert "already finished" in capsys.readouterr().out and ledger(root) == lines

    # 6. The report reads what the driver wrote.
    r = report.write_report(d, root.parent / "out")
    assert all(f["ic"] is not None for f in r["folds"])  # scored after the test runs
    assert r["arms"]["flat"]["per_day"]["net"] == 0 and len(r["folds"]) == 3 and len(r["ablations"]) == 3
    assert "FAKE" in (root.parent / "out" / "walkforward_report.md").read_text()

    # 7. A test run that was cut off (a use without a result) is not repeated without a reason.
    cut = next(e for e in lines if e["stage"] == "result" and (e["day"], e["ablation"], e["strategy"]) == (TEST_DAYS[-1], "free", "as_ml"))
    (root / "results" / "test_ledger.jsonl").write_text("".join(json.dumps(e) + "\n" for e in lines if e is not cut))
    (d / "finished.json").unlink()
    assert rw.execute(options(root)) == 3
    assert "did not finish" in capsys.readouterr().out and uses(root) == u
    assert rw.execute(options(root, rerun_reason="unit test: cut off")) == 0
    again = uses(root)
    assert again[(TEST_DAYS[-1], "free", "as_ml", "as")] == 2 and sum(again.values()) == sum(u.values()) + 1
    assert [e["rerun_reason"] for e in ledger(root) if e["stage"] == "simulate" and e["n_previous"]] == ["unit test: cut off"]


def row(net, fills, minutes=100):
    return {"net": net, "fills": fills, "minutes": minutes}


def test_choose_setting():
    assert rw.choose([row(5, 2), row(1, 100), row(3, 150)], 100) == (2, True)
    assert rw.choose([row(5, 100, 1000), row(3, 100, 100)], 100) == (1, True)  # per minute
    assert rw.choose([row(3, 100), row(3, 100)], 100) == (0, True)
    # Nobody reaches the floor: the most fills, then the higher PnL, then the earlier point.
    assert rw.choose([row(0, 0), row(-9, 80), row(4, 20)], 100) == (1, False)
    assert rw.choose([row(-9, 80), row(-2, 80), row(-2, 80)], 100) == (1, False)


def problems(**ablations):
    raw = fake_prereg()
    raw["ablations"] = ablations
    return rw.check_variants(rw.variants(wf_adapter.Prereg(raw)))


def test_ablations_that_would_stall_are_refused_at_the_start():
    raw = fake_prereg()
    grids = raw["grids"]
    assert problems(**raw["ablations"]) == []
    assert "repeat its test runs" in problems(a={})[0]
    assert "may not share a point" in problems(a={"selection": "a"})[0]
    other = {"as": [point(0), point(1)], "as_ml": grids["as_ml"]}
    assert "same AS grid" in problems(a={"selection": "a", "horizon_us": 5_000_000, "grids": other})[0]
    assert "used twice" in problems(a={"selection": "x", "horizon_us": 1}, b={"selection": "x", "horizon_us": 3})[0]
    assert "same settings twice" in problems(a={"config": {"seed": 2}}, b={"config": {"seed": 2}})[0]


def test_variants_with_one_model_share_its_run(tmp_path):
    raw = fake_prereg()
    raw["ablations"]["slow"] = {"selection": "slow", "horizon_us": 5_000_000}
    m = wf_adapter.Prereg(raw).models()
    assert m["skew"] is m["primary"] and m["free"] is m["primary"]
    assert len({m[k].exp_id for k in ("primary", "obi", "slow")}) == 3
    cmd = m["slow"].command([SYM], *[tmp_path] * 4, None)
    assert cmd[cmd.index("--ablation") + 1] == "slow" and cmd[cmd.index("--horizon") + 1] == "5000000us"
    raw["model"]["label_scale"] = 1
    with pytest.raises(ValueError, match="no option for label_scale"):
        wf_adapter.Prereg(raw).models()["primary"].command([SYM], *[tmp_path] * 4, None)


def test_the_fill_floor_must_be_registered():
    raw = fake_prereg()
    del raw["min_fills_per_day"]
    with pytest.raises(ValueError, match="min_fills_per_day"):
        rw.Evaluation(rw.Options(), wf_adapter.Prereg(raw))


def test_dry_run_writes_nothing(root, monkeypatch, capsys):
    before = sorted(root.rglob("*"))
    ev = rw.Evaluation(options(root), wf_adapter.Prereg.load(root / "configs" / "prereg.json"))
    assert ev.problems() == []
    rw.print_plan(ev)
    out = capsys.readouterr().out
    # per fold: 2 models; validation 4 + 2 (obi) + 2 (skew); test 4 + 2 (free) + 1 + 1
    assert "6 trainings, 24 validation runs, 24 test runs" in out
    assert [p for p in sorted(root.rglob("*")) if ".git" not in p.parts] == [p for p in before if ".git" not in p.parts]
