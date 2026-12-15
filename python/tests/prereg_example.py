"""A complete made-up pre-registration for tests. It is not the study's."""

import copy
import json
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
CASES = json.loads((REPO / "cpp/tests/fixtures/prereg_grids.json").read_text())


def fake_prereg(test_days=None, **changes) -> dict:
    cfg = json.loads((REPO / "configs/as_default.json").read_text())
    for k in ("name", "arm"):
        cfg.pop(k)
    for k in ("gamma", "requote_ticks", "extra_half_spread_ticks", "alpha", "beta"):
        cfg["as"].pop(k)
    for k in ("target_fills", "max_extra_ticks"):
        cfg["fill_matched"].pop(k)
    pre = {
        "schema": "mmsim-prereg-1", "frozen": True, "note": "FAKE example for unit tests",
        "test_days": test_days or {"BTCUSDT": [20250401, 20250501]},
        "primary_config": cfg, "grids": CASES[0]["grids"], "horizon_us": 1_000_000, "model_latency_us": 1000,
        "order_notional": 1000, "q_max_units": 5, "k_method": "fake", "primary_metric": "fake",
        "model": {"model": "lgbm", "objective": "l2", "features": ["obi_1"], "hparams": {"num_leaves": 15}, "seed": 42,
                  "num_threads": 8, "max_rounds": 2000, "early_stopping_rounds": 100, "label_scale": 1e4,
                  "huber_delta_sd": 1.0, "winsor_q": 0.001, "train_stride": 1, "control": "none", "pool": False},
        "ablations": {"seed2": {"config": {"seed": 2}}},
        "claim": {"rule": "both", "bootstrap_ci_level": 0.95, "bootstrap_resamples": 10_000,
                  "bootstrap_seed": 1, "wilcoxon_max_p": 0.05, "ablations": "holm"},
        "sim_seeds": [1, 2], "min_fills_per_day": 100,
        "dev_days": {str(d): "FAKE use" for d in (20241201, 20250101, 20250201, 20250301)},
        "dev_trials": [{"run_id": "FAKE_run", "purpose": "fake", "days": [20250201, 20250301], "n_runs": 1,
                        "failures": []}]}
    return copy.deepcopy(pre | changes)
