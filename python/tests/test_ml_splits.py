import json

import pytest

from mmml.ml.splits import TestDayReused, TestLedger, walk_forward_folds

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


def test_dev_days_are_never_test_days():
    from mmml.ml.splits import dev_days
    assert dev_days(DAYS) == tuple(DAYS[:4])
    assert not set(dev_days(DAYS)) & {f.test_date for f in walk_forward_folds(DAYS)}


def test_ledger_raises_on_second_evaluation_unless_rerun_reason(tmp_path):
    p = tmp_path / "test_ledger.jsonl"
    led = TestLedger(p)
    led.record("expA", "BTCUSDT", 20250501, git_commit="abc", prereg_sha256="ff", run_id="r1")
    with pytest.raises(TestDayReused):
        led.record("expA", "BTCUSDT", 20250501)
    with pytest.raises(TestDayReused):  # a fresh ledger object reads the same file
        TestLedger(p).record("expA", "BTCUSDT", 20250501)
    with pytest.raises(TestDayReused):  # a blank reason is not a reason
        led.record("expA", "BTCUSDT", 20250501, rerun_reason="  ")
    led.record("expA", "ETHUSDT", 20250501)  # other symbol
    led.record("expB", "BTCUSDT", 20250501)  # other experiment
    led.record("expA", "BTCUSDT", 20250501, stage="simulate")  # other stage
    r = led.record("expA", "BTCUSDT", 20250501, rerun_reason="fixed fill bug #12")
    assert r["n_previous"] == 1
    lines = [json.loads(x) for x in p.read_text().splitlines()]
    assert len(lines) == 5  # failed attempts are not logged; the explicit rerun is
    assert lines[0]["git_commit"] == "abc" and lines[0]["prereg_sha256"] == "ff" and lines[0]["day"] == 20250501
    assert lines[-1]["rerun_reason"] == "fixed fill bug #12"
    assert {"exp_id", "symbol", "day", "git_commit", "prereg_sha256", "timestamp_utc"} <= set(lines[0])
    assert not p.with_name(p.name + ".lock").exists()
    with pytest.raises(ValueError):
        led.record("../x", "BTCUSDT", 20250501)
