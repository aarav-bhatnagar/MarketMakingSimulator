import json

import pytest

from mmml.dev_trials import NOTES, collect, main
from mmml.prereg import check_dev_record

A, B = "20261201T000000Z_dev-a", "20261201T000001Z_study"


@pytest.fixture()
def tree(tmp_path):
    def put(path, obj):
        p = tmp_path / path
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_text(obj if isinstance(obj, str) else json.dumps(obj))

    put(f"runs/{A}/config.json", {"horizon_us": 1, "symbols": ["BTCUSDT"]})
    put(f"runs/{A}/inputs.json", {f"BTCUSDT_{d}.npy": {} for d in (20250201, 20250301)})
    put(f"runs/{A}/metrics.json", {})
    ok, crashed = (f"{B}/runs/20261201T00000{k}Z_x1_BTCUSDT_20250{m}01" for k, m in ((2, 2), (3, 3)))
    put(f"runs/{ok}/summary.json", {"checks": {"a": True, "n": 0}})
    put(f"runs/{crashed}/config.json", {})
    put(f"runs/{B}/results.csv", "cell,symbol,date,status\nx1,BTCUSDT,20250201,ok\nx2,BTCUSDT,20250201,exit3\n")
    put(f"runs/{B}/log.txt", "ok\nFAILED ('x3',) boom\n")
    put("runs/_exe/readme", "not a run")
    put("ledger.jsonl", "".join(json.dumps({"run_id": r, "symbol": "BTCUSDT", "day": 20250301}) + "\n"
                                for r in (A, "20261130T000000Z_dev-gone")))
    put("notes.json", {"dev_days": json.loads(NOTES.read_text())["dev_days"],
                       "purposes": {"dev-*": "signal", "study": "grid"},
                       "not_kept": [{"run_id": "old", "symbols": [], "days": [20241201], "purpose": "first smoke"}]})
    return tmp_path


def _collect(t):
    return collect(t / "runs", t / "ledger.jsonl", t / "notes.json")


def test_every_trial_is_listed_with_its_failures(tree):
    rec = _collect(tree)
    by = {t["run_id"]: t for t in rec["dev_trials"]}
    assert list(by) == ["20261130T000000Z_dev-gone", A, B, "old"]
    assert by[A]["days"] == [20250201, 20250301] and by[A]["failures"] == [] and by[A]["purpose"] == "signal"
    assert "directory is missing" in by["20261130T000000Z_dev-gone"]["failures"][0]
    s = by[B]
    assert s["kind"] == "study" and s["n_runs"] == len(s["runs"]) == 2 and s["days"] == [20250201, 20250301]
    assert len(s["failures"]) == 3  # no summary, exit code in the table, line in the log
    check_dev_record(**rec)


def test_a_trial_without_a_purpose_is_an_error(tree):
    (tree / "runs" / "20261201T000009Z_new").mkdir()
    with pytest.raises(ValueError, match="no purpose for 20261201T000009Z_new"):
        _collect(tree)


def test_check_finds_a_trial_added_after_the_prereg(tree):
    args = ["--dev-runs", str(tree / "runs"), "--ledger", str(tree / "ledger.jsonl"), "--notes", str(tree / "notes.json")]
    assert main([*args, "--out", str(tree / "rec.json")]) == 0
    assert main([*args, "--check", str(tree / "rec.json")]) == 0
    (tree / "runs" / "20261201T000009Z_dev-b").mkdir()
    assert main([*args, "--check", str(tree / "rec.json")]) == 1


def test_extra_roots_and_required_runs(tree):
    notes = json.loads((tree / "notes.json").read_text())
    rid = "20261201T000005Z_flat_BTCUSDT_20241201"
    notes |= {"required": [rid], "purposes": {**notes["purposes"], "flat_*": "no quotes"}}
    (tree / "notes.json").write_text(json.dumps(notes))
    with pytest.raises(ValueError, match=f"--extra-root: {rid}"):
        _collect(tree)
    roots = []
    for k in ("w1", "w2"):  # the same run in two checkouts
        roots.append(tree / k)
        for name in (rid, "20261201T000006Z_x_SYNTHETIC_20000101"):
            (roots[-1] / name).mkdir(parents=True)
            (roots[-1] / name / "summary.json").write_text(json.dumps(
                {"arm": "flat", "minutes_scored": 59.02, "pnl": {"net": 0.0}, "fills": 0, "checks": {"ok": True}}))
    rec = collect(tree / "runs", tree / "ledger.jsonl", tree / "notes.json", roots)
    mine = [t for t in rec["dev_trials"] if t["run_id"] >= "20261201T000005Z" and t["run_id"] != "old"]
    assert len(mine) == 1 and mine[0]["days"] == [20241201] and mine[0]["failures"] == []
    assert mine[0]["results"] == {rid: {"arm": "flat", "minutes": 59.0, "net": 0.0, "fills": 0}}


def test_the_notes_say_that_d3_and_d4_were_used():
    days = json.loads(NOTES.read_text())["dev_days"]
    assert all("Used for development" in days[d] for d in ("20250201", "20250301"))
