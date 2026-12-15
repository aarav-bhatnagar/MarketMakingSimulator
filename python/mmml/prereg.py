"""The frozen pre-registration (SPEC 7.1): grid rules, model configurations and loading.

``check_grid_parity`` makes the same checks as ``check_grids`` in cpp/apps/day_guard.hpp; both
test suites read cpp/tests/fixtures/prereg_grids.json. A grid point holds the five tuned fields
of mmsim's ``as`` block, and each of the first three in exactly one of its two units.
"""

from __future__ import annotations

import hashlib
import json
from pathlib import Path

from mmml.ml.splits import DEV_DATES

# (ticks, basis points)
UNIT_PAIRS = (("gamma", "gamma_bp"), ("requote_ticks", "requote_bps"),
              ("extra_half_spread_ticks", "extra_half_spread_bps"))
WIDTHS = UNIT_PAIRS[2]


def _key(p: dict) -> tuple:
    return tuple(sorted(p.items()))


def _check_point(arm: str, p: dict) -> None:
    if not isinstance(p, dict) or len(p) != 5:
        raise ValueError(f"grids: {arm} point {p} must hold the five tuned fields")
    for pair in (*UNIT_PAIRS, ("alpha",), ("beta",)):
        if sum(f in p for f in pair) != 1:
            raise ValueError(f"grids: {arm} point {p} must give {pair[0]} in exactly one form")
    if any(isinstance(v, bool) or not isinstance(v, (int, float)) for v in p.values()):
        raise ValueError(f"grids: {arm} point {p} has a value that is not a number")


def check_grid_parity(as_grid: list[dict], ml_grid: list[dict]) -> int:
    """Both arms get the same number of distinct configurations in one unit, both can widen,
    and every ML configuration with alpha = beta = 0 is also an AS configuration. Returns the
    count."""
    for arm, g in (("as", as_grid), ("as_ml", ml_grid)):
        if not isinstance(g, list) or not g:
            raise ValueError(f"grids: {arm} must be a non-empty list of points")
        for p in g:
            _check_point(arm, p)
            if set(p) != set(as_grid[0]):
                raise ValueError("grids: the points mix ticks and basis points")
        if len({_key(p) for p in g}) != len(g):
            raise ValueError(f"grids: {arm} has duplicates")
        if len({p[w] for p in g for w in WIDTHS if w in p}) < 2:
            raise ValueError(f"grids: {arm} cannot widen its quotes")
    if any(p["alpha"] or p["beta"] for p in as_grid):
        raise ValueError("grids: as uses the signal")
    as_keys = {_key(p) for p in as_grid}
    for p in ml_grid:
        if not p["alpha"] and not p["beta"] and _key(p) not in as_keys:
            raise ValueError(f"grids: as lacks the as_ml point {p}")
    if len(as_grid) != len(ml_grid):
        raise ValueError(f"grids: unequal tuning budget: as {len(as_grid)}, as_ml {len(ml_grid)}")
    return len(as_grid)


def check_grids(grids: dict) -> int:
    if not isinstance(grids, dict) or set(grids) != {"as", "as_ml"}:
        raise ValueError("grids: need exactly the lists as and as_ml")
    return check_grid_parity(grids["as"], grids["as_ml"])


# The complete model configuration: the names of TrainConfig, the fixed hyperparameters and the
# training pool. The horizon is the separate key horizon_us, which mmsim reads too.
MODEL_KEYS = ("model", "objective", "features", "hparams", "seed", "num_threads", "max_rounds",
              "early_stopping_rounds", "label_scale", "huber_delta_sd", "winsor_q", "train_stride", "control", "pool")
REQUIRED = ("test_days", "min_fills_per_day", "primary_config", "grids", "horizon_us", "model_latency_us", "order_notional", "q_max_units",
            "k_method", "primary_metric", "ablations", "model", "claim", "sim_seeds", "dev_days", "dev_trials")
BOOTSTRAP_RESAMPLES = 10_000  # SPEC 8
ABLATION_KEYS = {"config", "selection", "horizon_us", "grids", "model"}


def _canonical(x):
    if isinstance(x, bool) or not isinstance(x, (int, float, dict, list, tuple)):
        return x
    if isinstance(x, dict):
        return {k: _canonical(v) for k, v in x.items()}
    return float(x) if isinstance(x, (int, float)) else [_canonical(v) for v in x]


def model_spec(pre: dict, variant: str = "primary") -> dict:
    """Model configuration of the primary model or of a listed ablation, with its horizon."""
    if variant == "primary":
        return {**pre["model"], "horizon_us": pre["horizon_us"]}
    if variant not in pre["ablations"]:
        raise ValueError(f"ablation {variant!r} is not listed in the prereg")
    ab = pre["ablations"][variant]
    return {**pre["model"], **ab.get("model", {}), "horizon_us": ab.get("horizon_us", pre["horizon_us"])}


def same_model(pre: dict, variant: str) -> list[str]:
    """All variants with the model configuration of ``variant``; they can share its signal runs."""
    want = _canonical(model_spec(pre, variant))
    return [v for v in ("primary", *pre["ablations"]) if _canonical(model_spec(pre, v)) == want]


def model_exp_id(spec: dict) -> str:
    """Experiment ID of a signal run: a hash of the model configuration only, so that a new
    name cannot hide a repeat."""
    return "sig-" + hashlib.sha256(json.dumps(_canonical(spec), sort_keys=True).encode()).hexdigest()[:16]


def spec_differences(run: dict, want: dict) -> list[str]:
    run, want = _canonical(run), _canonical(want)
    return [f"{k}: run has {run.get(k)!r}, prereg has {want.get(k)!r}" for k in sorted(set(run) | set(want))
            if run.get(k) != want.get(k) or (k in run) != (k in want)]


def _check_model(spec: dict, name: str) -> None:
    if set(spec) != {*MODEL_KEYS, "horizon_us"}:
        raise ValueError(f"model: {name} must have exactly the keys {', '.join(MODEL_KEYS)}; "
                         f"differs in {sorted(set(spec) ^ {*MODEL_KEYS, 'horizon_us'})}")
    if not isinstance(spec["hparams"], dict) or not spec["hparams"]:
        raise ValueError(f"model: {name} needs fixed hparams")
    if not isinstance(spec["features"], list) or not spec["features"]:
        raise ValueError(f"model: {name} needs the list of features")


def _check_claim(c: dict) -> None:
    """Both tests carry the headline; every other comparison is a Holm-adjusted ablation."""
    keys = {"rule", "bootstrap_ci_level", "bootstrap_resamples", "bootstrap_seed", "wilcoxon_max_p", "ablations"}
    if not isinstance(c, dict) or set(c) != keys:
        raise ValueError(f"claim: needs exactly {', '.join(sorted(keys))}")
    if c["bootstrap_resamples"] != BOOTSTRAP_RESAMPLES:
        raise ValueError(f"claim: bootstrap_resamples must be {BOOTSTRAP_RESAMPLES} (SPEC 8)")
    if type(c["bootstrap_seed"]) is not int or c["bootstrap_seed"] < 0:
        raise ValueError("claim: bootstrap_seed must be a non-negative integer")
    if c["rule"] != "both" or c["bootstrap_ci_level"] != 0.95 or c["ablations"] != "holm":
        raise ValueError('claim: rule must be "both", bootstrap_ci_level 0.95 and ablations "holm"')
    if isinstance(c["wilcoxon_max_p"], bool) or not 0 < c["wilcoxon_max_p"] <= 0.05:
        raise ValueError("claim: wilcoxon_max_p must be in (0, 0.05]")


def _check_seeds(pre: dict) -> None:
    """sim_seeds = [seed of primary_config, then the seeds of the seed ablations]."""
    seeds = pre["sim_seeds"]
    if not isinstance(seeds, list) or not seeds or len(set(seeds)) != len(seeds):
        raise ValueError("sim_seeds: need a list of distinct seeds")
    used = {ab["config"]["seed"] for ab in pre["ablations"].values() if "seed" in ab.get("config", {})}
    if seeds[0] != pre["primary_config"].get("seed"):
        raise ValueError("sim_seeds: the first must be the seed of primary_config")
    if set(seeds[1:]) != used - {seeds[0]}:
        raise ValueError(f"sim_seeds: {seeds[1:]} must be the seeds of the listed ablations {sorted(used)}")


def _text(x) -> bool:
    return isinstance(x, str) and bool(x.strip())


def check_dev_record(dev_days: dict, dev_trials: list[dict]) -> None:
    """What each dev day was used for, and every development trial (mmml.dev_trials writes both)."""
    if not isinstance(dev_days, dict) or set(dev_days) != {str(d) for d in DEV_DATES} or \
            not all(_text(v) for v in dev_days.values()):
        raise ValueError(f"dev_days: need the use of each of {DEV_DATES}")
    if not isinstance(dev_trials, list) or not dev_trials:
        raise ValueError("dev_trials: need the list of development trials")
    for t in dev_trials:
        if not isinstance(t, dict) or not _text(t.get("run_id")) or not _text(t.get("purpose")):
            raise ValueError(f"dev_trials: {t} needs a run_id and a purpose")
        if not isinstance(t.get("failures"), list) or not isinstance(t.get("n_runs"), int) or \
                not isinstance(t.get("days"), list):
            raise ValueError(f"dev_trials: {t['run_id']} needs n_runs, days and the list of failures")
        if not set(t["days"]) <= set(DEV_DATES):
            raise ValueError(f"dev_trials: {t['run_id']} used days that are not dev days: {t['days']}")
    ids = [t["run_id"] for t in dev_trials]
    if len(set(ids)) != len(ids):
        raise ValueError("dev_trials: duplicate run_id")


def load_prereg(path: Path) -> dict:
    """The pre-registration, refused unless it is frozen and complete and its parts are valid.
    mmsim checks primary_config and the selections against each run."""
    pre = json.loads(Path(path).read_text(encoding="utf-8"))
    if not isinstance(pre, dict) or pre.get("schema") != "mmsim-prereg-1" or pre.get("frozen") is not True:
        raise ValueError(f"{path}: not a frozen mmsim-prereg-1 file")
    missing = [k for k in REQUIRED if pre.get(k) is None]
    if missing:
        raise ValueError(f"{path}: missing {', '.join(missing)}")
    for sym, days in pre["test_days"].items():
        if not days or days != sorted(set(days)) or days[0] <= DEV_DATES[-1]:
            raise ValueError(f"{path}: test_days of {sym} must be sorted, distinct and later than the dev days")
    check_grids(pre["grids"])
    _check_model(model_spec(pre), "primary")
    floor = pre["min_fills_per_day"]
    if type(floor) is not int or floor < 1:
        raise ValueError("min_fills_per_day must be a whole number of at least 1 (the fill floor of SPEC 8)")
    _check_claim(pre["claim"])
    _check_seeds(pre)
    check_dev_record(pre["dev_days"], pre["dev_trials"])
    models = {"primary": model_spec(pre)}  # selection name -> its one model
    for name, ab in pre["ablations"].items():
        if name == "primary" or not set(ab) <= ABLATION_KEYS:
            raise ValueError(f"{path}: ablation {name}: bad name or unknown keys {sorted(set(ab) - ABLATION_KEYS)}")
        spec = model_spec(pre, name)
        _check_model(spec, name)
        if spec_differences(spec, models.setdefault(ab.get("selection", "primary"), spec)):
            raise ValueError(f"{path}: ablation {name} has another model or horizon, so it needs its own selection")
        if "grids" in ab:
            if ab.get("selection", "primary") == "primary":
                raise ValueError(f"{path}: ablation {name} has its own grids, so it needs its own selection")
            check_grids(ab["grids"])
    return pre
