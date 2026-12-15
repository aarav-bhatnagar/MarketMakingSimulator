import json
from pathlib import Path

import pytest

from mmml.prereg import check_grids, load_prereg

CASES = json.loads((Path(__file__).resolve().parents[2] / "cpp/tests/fixtures/prereg_grids.json").read_text())


@pytest.mark.parametrize("case", CASES, ids=lambda c: c["name"])
def test_grid_rules_shared_with_mmsim(case):  # cpp/tests/test_day_guard.cpp reads the same cases
    if case["error"] is None:
        assert check_grids(case["grids"]) == len(case["grids"]["as"])
    else:
        with pytest.raises(ValueError, match=case["error"]):
            check_grids(case["grids"])


@pytest.mark.parametrize("g", [None, [], {"as": CASES[0]["grids"]["as"]}, {"gamma": [1, 2]}])
def test_grids_need_both_lists(g):
    with pytest.raises(ValueError, match="as and as_ml"):
        check_grids(g)


def test_load_prereg(tmp_path):
    p = tmp_path / "FAKE_prereg.json"
    good = {"schema": "mmsim-prereg-1", "frozen": True, "grids": CASES[0]["grids"]}
    own = {"grids": CASES[1]["grids"]}
    for j, err in ((good, None), (good | {"frozen": False}, "frozen"), (good | {"grids": CASES[3]["grids"]}, "unequal"),
                   (good | {"ablations": {"a": own}}, "own selection"),
                   (good | {"ablations": {"a": own | {"selection": "a"}}}, None)):
        p.write_text(json.dumps(j))
        if err is None:
            assert load_prereg(p) == j
        else:
            with pytest.raises(ValueError, match=err):
                load_prereg(p)
