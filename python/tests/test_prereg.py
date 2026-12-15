import copy
import json

import pytest

from mmml.prereg import REQUIRED, check_grids, load_prereg, model_exp_id, model_spec, same_model
from prereg_example import CASES, fake_prereg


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


def _load(tmp_path, pre):
    p = tmp_path / "FAKE_prereg.json"
    p.write_text(json.dumps(pre))
    return load_prereg(p)


def _with(path, value):
    pre = fake_prereg()
    *head, last = path.split("/")
    at = pre
    for k in head:
        at = at[int(k) if isinstance(at, list) else k]
    at[last] = value
    return pre


def test_load_prereg(tmp_path):
    good = fake_prereg()
    assert _load(tmp_path, good) == good
    for k in REQUIRED:
        with pytest.raises(ValueError, match=f"missing {k}"):
            _load(tmp_path, {a: b for a, b in good.items() if a != k})


OWN = {"grids": CASES[1]["grids"]}
TRIAL = fake_prereg()["dev_trials"][0]


@pytest.mark.parametrize("path, value, err", [
    ("frozen", False, "frozen"),
    ("grids", CASES[3]["grids"], "unequal"),
    ("ablations/a", OWN, "own selection"),
    ("ablations/a", OWN | {"selection": "a"}, None),
    ("test_days/BTCUSDT", [20250301, 20250401], "later than the dev days"),
    ("test_days/BTCUSDT", [20250501, 20250401], "sorted"),
    # model configuration
    ("model/hparams", {}, "hparams"),
    ("model/features", [], "features"),
    ("model/extra", 1, "extra"),
    ("model", {"model": "lgbm"}, "exactly the keys"),
    ("ablations/ridge", {"model": {"model": "ridge", "hparams": {"alpha": 1}}}, "own selection"),
    ("ablations/ridge", {"model": {"model": "ridge", "hparams": {"alpha": 1}}, "selection": "ridge"}, None),
    ("ablations/ridge", {"model": {"typo": 1}, "selection": "ridge"}, "typo"),
    ("ablations/h5", {"horizon_us": 5_000_000}, "own selection"),
    ("ablations/h5", {"horizon_us": 5_000_000, "selection": "h5"}, None),
    ("ablations/x", {"modle": {}}, "modle"),
    # the claim needs both tests
    ("claim/rule", "either", "claim"),
    ("claim/ablations", "none", "claim"),
    ("claim/bootstrap_ci_level", 0.9, "claim"),
    ("claim/bootstrap_resamples", 1000, "bootstrap_resamples"),
    ("claim/bootstrap_seed", None, "bootstrap_seed"),
    ("claim/bootstrap_seed", -1, "bootstrap_seed"),
    ("claim/wilcoxon_max_p", 0.1, "wilcoxon_max_p"),
    ("claim", {"rule": "both"}, "claim"),
    # seeds
    ("sim_seeds", [2, 1], "seed of primary_config"),
    ("sim_seeds", [1], "listed ablations"),
    ("sim_seeds", [1, 2, 3], "listed ablations"),
    ("sim_seeds", [], "sim_seeds"),
    # development record
    ("dev_days", {"20250301": "used"}, "dev_days"),
    ("dev_days/20250201", " ", "dev_days"),
    ("dev_trials", [], "dev_trials"),
    ("dev_trials", [TRIAL, TRIAL], "duplicate"),
    ("dev_trials", [TRIAL | {"purpose": ""}], "purpose"),
    ("dev_trials", [TRIAL | {"failures": None}], "failures"),
    ("dev_trials", [TRIAL | {"days": [20250401]}], "not dev days"),
])
def test_prereg_rules(tmp_path, path, value, err):
    pre = _with(path, value)
    if err is None:
        assert _load(tmp_path, pre) == pre
    else:
        with pytest.raises(ValueError, match=err):
            _load(tmp_path, pre)


def test_exp_id_depends_on_the_model_configuration_only():
    pre = fake_prereg(ablations={"same": {"selection": "s"}, "seed": {"selection": "t", "model": {"seed": 43}}})
    a = model_exp_id(model_spec(pre))
    assert a == model_exp_id(model_spec(pre, "same")) != model_exp_id(model_spec(pre, "seed"))
    assert same_model(pre, "primary") == same_model(pre, "same") == ["primary", "same"]
    assert same_model(pre, "seed") == ["seed"]
    ints = copy.deepcopy(pre)
    ints["model"]["label_scale"] = 10000  # 1e4 spelled differently
    assert model_exp_id(model_spec(ints)) == a
    for k, v in (("horizon_us", 5_000_000), ("model", pre["model"] | {"hparams": {"num_leaves": 16}})):
        assert model_exp_id(model_spec(pre | {k: v})) != a
