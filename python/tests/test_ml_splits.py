import json
import re
from pathlib import Path

import pytest

from mmml.ml.splits import (DEV_DATES, LEDGER_KEYS, DevLedger, NotTestedYet, PreregChanged, SignalNotLogged, TestDayReused, TestLedger,
                            dev_days, walk_forward_folds)

LEDGER_FIXTURE = Path(__file__).resolve().parents[2] / "cpp" / "tests" / "fixtures" / "test_ledger.jsonl"

DAYS = [20241201, 20250101, 20250201, 20250301, 20250401, 20250501, 20250601, 20250701, 20250801, 20250901,
        20251001, 20251101]


def test_twelve_days_give_eight_folds_per_spec():
    shuffled = DAYS[5:] + DAYS[:5]
    folds = walk_forward_folds(shuffled)  # must sort
    assert len(folds) == 8
    for f in folds:
        i = f.test_index
        assert f.train_dates == tuple(DAYS[: i - 2])  # d_1..d_{i-2}, expanding
        assert f.val_date == DAYS[i - 2]  # d_{i-1}
        assert f.test_date == DAYS[i - 1]  # d_i
        assert f.val_date not in f.train_dates and f.test_date not in f.train_dates
        assert max(f.train_dates) < f.val_date < f.test_date
    assert folds[0].test_index == 5 and folds[0].train_dates == tuple(DAYS[:3])
    assert folds[-1].test_date == DAYS[-1] and len(folds[-1].train_dates) == 10
    tests = [f.test_date for f in folds]
    assert len(tests) == len(set(tests)) == 8 and tests == DAYS[4:]


def test_split_argument_checks():
    with pytest.raises(ValueError):
        walk_forward_folds(DAYS, min_test_index=2)
    with pytest.raises(ValueError):
        walk_forward_folds(DAYS + [DAYS[0]])
    assert walk_forward_folds(DAYS[:4]) == []


def test_dev_days_are_the_fixed_dates_shared_with_mmsim():
    guard = (Path(__file__).resolve().parents[2] / "cpp/apps/day_guard.hpp").read_text(encoding="utf-8")
    dates = re.search(r"kDevDays\{([\d, ]+)\}", guard).group(1)
    assert tuple(int(d) for d in dates.split(",")) == DEV_DATES == tuple(DAYS[:4])
    assert dev_days(DAYS, 4) == tuple(DAYS[:3])
    for days, i in ((DAYS, 6), (DAYS, 2), (DAYS[1:], 5), ([20241101, *DAYS], 5), (DAYS[:3], 4),
                    ([*DAYS[:2], *DAYS[3:]], 5)):
        with pytest.raises(ValueError, match="dev days|min_test_index"):
            walk_forward_folds(days, i)
        with pytest.raises(ValueError, match="dev days|min_test_index"):
            dev_days(days, i)


def test_dev_days_are_never_test_days():
    assert dev_days(DAYS) == tuple(DAYS[:4])
    assert not set(dev_days(DAYS)) & {f.test_date for f in walk_forward_folds(DAYS)}


def test_ledger_raises_on_second_evaluation_unless_rerun_reason(tmp_path):
    p = tmp_path / "test_ledger.jsonl"
    led = TestLedger(p)
    ff = {"prereg_sha256": "ff"}
    led.record("expA", "BTCUSDT", 20250501, git_commit="abc", run_id="r1", **ff)
    with pytest.raises(TestDayReused):
        led.record("expA", "BTCUSDT", 20250501, **ff)
    with pytest.raises(TestDayReused):  # a fresh ledger object reads the same file
        TestLedger(p).record("expA", "BTCUSDT", 20250501, **ff)
    with pytest.raises(TestDayReused):  # a blank reason is not a reason
        led.record("expA", "BTCUSDT", 20250501, rerun_reason="  ", **ff)
    led.record("expA", "ETHUSDT", 20250501, **ff)  # other symbol
    led.record("expB", "BTCUSDT", 20250501, **ff)  # other experiment
    led.record("expA", "BTCUSDT", 20250501, stage="simulate", **ff)  # other stage
    r = led.record("expA", "BTCUSDT", 20250501, rerun_reason="fixed fill bug #12", **ff)
    assert r["n_previous"] == 1
    lines = [json.loads(x) for x in p.read_text().splitlines()]
    assert len(lines) == 5  # failed attempts are not logged; the explicit rerun is
    assert lines[0]["git_commit"] == "abc" and lines[0]["prereg_sha256"] == "ff" and lines[0]["day"] == 20250501
    assert lines[-1]["rerun_reason"] == "fixed fill bug #12"
    assert {"exp_id", "symbol", "day", "git_commit", "prereg_sha256", "timestamp_utc"} <= set(lines[0])
    assert not p.with_name(p.name + ".lock").exists()
    with pytest.raises(ValueError):
        led.record("../x", "BTCUSDT", 20250501)


def test_ledger_refuses_another_prereg(tmp_path):
    led = TestLedger(tmp_path / "l.jsonl")
    led.record("expA", "BTCUSDT", 20250501, prereg_sha256="ff")
    for other in ("ee", None):
        with pytest.raises(PreregChanged, match="prereg_sha256"):
            led.record("expB", "BTCUSDT", 20250601, prereg_sha256=other, rerun_reason="no excuse")
    assert len(led.entries()) == 1


def test_ledger_fixture_shared_with_mmsim(tmp_path):
    # cpp/tests/test_day_guard.cpp makes the same checks on this file, and test_mmsim_main.cpp
    # compares the keys that mmsim writes with its "simulate" line.
    led = TestLedger(LEDGER_FIXTURE)
    signal, sim0, sim1 = led.entries()
    assert (signal["stage"], sim0["stage"], sim1["sim_index"]) == ("signal", "simulate", 1)
    f = "f" * 64
    assert len(led.uses("sim-0123456789abcdef", "TEST", 20250401, "simulate")) == 1  # one search, one use
    with pytest.raises(TestDayReused):
        led.check("sim-0123456789abcdef", "TEST", 20250401, "simulate", " ", f)
    led.check("sim-0123456789abcdef", "TEST", 20250401, "simulate", "why", f)
    led.check("sim-0123456789abcdef", "TEST", 20250501, "simulate", None, f)
    led.check("FAKE_exp", "TEST", 20250401, "simulate", None, f)
    with pytest.raises(TestDayReused):
        led.check("FAKE_exp", "TEST", 20250401, "signal", None, f)
    with pytest.raises(PreregChanged):
        led.check("FAKE_exp", "TEST", 20250401, "signal", "why", "other")

    # The Python writer produces the fixture's keys, also after mmsim lines.
    p = tmp_path / "l.jsonl"
    p.write_bytes(LEDGER_FIXTURE.read_bytes())
    rec = TestLedger(p).record("FAKE_exp2", "TEST", 20250401, git_commit="a" * 40, prereg_sha256=f, run_id="r",
                               model_sha256="1" * 64, variant="primary")
    assert set(rec) == set(signal) and set(LEDGER_KEYS) <= set(sim0)
    assert len(TestLedger(p).entries()) == 4 and b"\r" not in p.read_bytes()

    p.write_text('{"symbol": "TEST", "date": 20250401}\n')  # the line format before the shared schema
    with pytest.raises(ValueError, match="lacks exp_id"):
        TestLedger(p).entries()


def test_the_model_must_come_from_the_folds_signal_run():
    # cpp/tests/test_day_guard.cpp makes the same checks on this file.
    led, ok = TestLedger(LEDGER_FIXTURE), ("TEST", 20250401, "1" * 64, "f" * 64, ["slow", "primary"])
    assert led.require_signal(*ok)["run_id"] == "FAKE_signal_run"
    for i, v in enumerate(("BTCUSDT", 20250501, "2" * 64, "other", ["slow"])):
        with pytest.raises(SignalNotLogged, match="no signal line"):
            led.require_signal(*ok[:i], v, *ok[i + 1:])


def test_validation_only_after_the_test_runs(tmp_path):
    # cpp/tests/test_day_guard.cpp makes the same checks on this file.
    src = LEDGER_FIXTURE.with_name("validation_ledger.jsonl")
    led, f = TestLedger(src), "f" * 64
    for strategy in ("as", "as_ml"):
        led.check("v", "TEST", 20250401, "validation", None, f, strategy)
        for day in (20250501, 20250601, 20250701, 20250801, 20250901, 20251001):
            with pytest.raises(NotTestedYet, match="primary/as_ml"):
                led.check("v", "TEST", day, "validation", "no excuse", f, strategy)
        with pytest.raises(NotTestedYet):
            TestLedger(tmp_path / "none.jsonl").check("v", "TEST", 20250401, "validation", None, f, strategy)
    with pytest.raises(NotTestedYet, match="slow/as_ml"):
        led.check("v", "TEST", 20250401, "validation", None, f, "as_ml", "slow")
    # record() applies the rule as well.
    p = tmp_path / "l.jsonl"
    p.write_bytes(src.read_bytes())
    TestLedger(p).record("v", "TEST", 20250401, stage="validation", prereg_sha256=f, strategy="as_ml")
    with pytest.raises(NotTestedYet):
        TestLedger(p).record("v", "TEST", 20250501, stage="validation", prereg_sha256=f, strategy="as_ml")


def test_dev_ledger_takes_dev_days_without_a_prereg(tmp_path):
    led = DevLedger(tmp_path / "dev.jsonl")
    assert led.record("e", "BTCUSDT", 20250301)["prereg_sha256"] is None
    with pytest.raises(TestDayReused):
        led.record("e", "BTCUSDT", 20250301)
    with pytest.raises(ValueError, match="not a dev day"):
        led.record("e", "BTCUSDT", 20250401)
    with pytest.raises(ValueError, match="no prereg_sha256"):
        led.record("e2", "BTCUSDT", 20250301, prereg_sha256="ff")
    assert len(led.entries()) == 1
