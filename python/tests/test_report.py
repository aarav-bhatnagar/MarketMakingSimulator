"""mmml.report on made-up finished runs with planted effects."""

import json

import numpy as np
import pytest

from mmml import report
from mmml.ml.rundir import write_json
from mmml.wf_adapter import Claim

DATES = (20250401, 20250501, 20250601, 20250701, 20250801, 20250901, 20251001, 20251101)
MINUTES = 600


RULE = Claim(0.95, 0.05, 1, 500)
TRIALS = [{"run_id": "FAKE_a", "purpose": "AS | tuning", "days": [20241201], "n_runs": 264, "failures": []},
          {"run_id": "FAKE_b", "purpose": "signal", "days": [20250301], "n_runs": 1, "failures": ["x"]}]


def fake_run(tmp_path, ml_shift, base_mean=-0.05, ablations=None, dates=DATES, ml_trades=True, seed=0, max_p=0.05):
    """AS = common noise + base_mean per minute; AS+ML = the same noise + a little of its own + ml_shift."""
    rng, records = np.random.default_rng(seed), []
    d = tmp_path / "20990101T000000Z_walkforward"

    def add(variant, strategy, arm, sym, day, changes, fills, **extra):
        rel = f"sims/{sym}_{day}/{variant}/{strategy}-{arm}/run"
        p = d / rel
        p.mkdir(parents=True)
        late = sym == "ETHUSDT"  # its scoring starts two minutes later
        x = changes[2:] if late else changes
        ts = (1_700_000_040_000_000 // 60_000_000 + (2 if late else 0) + np.arange(len(x) + 1)) * 60_000_000
        eq = np.concatenate([[0], np.cumsum(x)])
        with open(p / "pnl_1min.csv", "w") as f:
            f.write("ts_us,equity_mid,equity_liq,position_lots,fees\n")
            f.writelines(f"{t},{e:.9f},{e - 0.01:.9f},{i % 3},0\n" for i, (t, e) in enumerate(zip(ts, eq)))
        net = float(x.sum())
        write_json(p / "summary.json", {
            "fills": fills, "minutes_scored": len(x), "sizing": {"order_size_lots": 1, "q_max_lots": 5},
            "pnl": {"net": net, "spread_capture": 0.1 * fills, "inventory": net + 0.1 * fills, "maker_fees": 0.2 * fills,
                    "eod_exit_cost": 0.0, "adverse_selection_1s": -0.1 * fills, "traded_notional": 1000.0 * fills}})
        records.append({"variant": variant, "strategy": strategy, "arm": arm, "symbol": sym, "test_day": day, "run": rel,
                        "fold_json": None, "chosen": {"setting": {"gamma_bp": 0.1, "requote_bps": 0, "extra_half_spread_bps": 2,
                                                                  "alpha": 0, "beta": 0.5 if strategy == "as_ml" else 0},
                                                      "floor_met": day != DATES[0]}, **extra})
    for day in dates:
        for sym in ("BTCUSDT", "ETHUSDT"):
            common = rng.normal(base_mean, 1, MINUTES)
            ml = (common + rng.normal(ml_shift, 0.1, MINUTES)) * ml_trades
            add("primary", "as", "as", sym, day, common, 200)
            add("primary", "as_ml", "as", sym, day, ml, 180 * ml_trades)
            add("primary", "as", "flat", sym, day, np.zeros(MINUTES), 0)
            add("primary", "as", "fill_matched", sym, day, common * 0.9, 180, matched=day != DATES[1])
            for name in ablations or {}:
                add(name, "as", "as", sym, day, common, 200)
                add(name, "as_ml", "as", sym, day, common + rng.normal(0, 0.1, MINUTES), 200)
    write_json(d / "finished.json", {
        "run_id": d.name, "prereg_sha256": "0" * 64, "git_commit": "f" * 40, "min_fills_per_day": 100, "test_day_uses": 64,
        "test_day_repeats": 0, "records": records,
        "prereg": {"note": "FAKE, made-up numbers", "horizon_us": 5_000_000, "dev_trials": TRIALS,
                   "claim": {"rule": "both", "bootstrap_ci_level": 0.95, "wilcoxon_max_p": max_p, "ablations": "holm",
                             "bootstrap_seed": 1, "bootstrap_resamples": 500},
                   "primary_config": {"adverse_horizon_ms": 1000, "exec": {
                       "maker_bps": 2, "taker_bps": 5, "entry_latency_us": 5000, "cancel_latency_us": 5000, "model_latency_us": 1000}},
                   "ablations": ablations or {}}})
    return d


ABLATIONS = {"rebate": {"config": {"exec": {"maker_bps": -0.5}}},
             "slow": {"config": {"exec": {"entry_latency_us": 50000, "cancel_latency_us": 50000}}},
             "seed2": {"config": {"seed": 2}},
             "linear": {"selection": "linear"}}


@pytest.mark.parametrize("shift, outcome, words", [
    (0.04, "improvement", "Evidence of an improvement"),
    (0.0, "none", "No evidence of improvement"),
    (-0.04, "deterioration", "Evidence of a deterioration")])
def test_planted_effects(tmp_path, shift, outcome, words):
    r = report.write_report(fake_run(tmp_path, shift), tmp_path / "out")
    assert r["verdict"] == outcome
    text = (tmp_path / "out" / "walkforward_report.md").read_text()
    assert words in text
    s = r["headline"]["sharpe"]
    assert s["delta"] == pytest.approx(s["candidate"] - s["baseline"])
    assert s["ci"][0] < shift * np.sqrt(525600) < s["ci"][1]  # the planted difference (unit sd)
    if outcome != "improvement":
        assert "Evidence of an improvement" not in text


def test_negative_sharpe_is_a_difference_and_not_a_profit(tmp_path):
    r = report.write_report(fake_run(tmp_path, 0.04, base_mean=-0.2), tmp_path / "out")
    assert r["verdict"] == "improvement" and r["headline"]["sharpe"]["candidate"] < 0
    assert "a smaller loss is not a profit" in r["verdict_text"] and "%" not in r["verdict_text"].replace("95%", "")


def test_full_report_content(tmp_path):
    r = report.write_report(fake_run(tmp_path, 0.0, ablations=ABLATIONS), tmp_path / "out")
    text = (tmp_path / "out" / "walkforward_report.md").read_text()
    assert [a["group"] for a in r["ablations"]] == ["fees", "latency", "seed", "model"]
    raw = [a["comparison"]["sharpe"]["p_up"] for a in r["ablations"]]
    assert all(a["p_holm"] >= p for a, p in zip(r["ablations"], raw)) and max(a["p_holm"] for a in r["ablations"]) >= min(1, 4 * min(raw))
    for part in ("rebate: maker -0.5 bp", "entry 50 ms, cancel 50 ms", "5 s label horizon", "on 14 of 16", "2 trials with 265 runs, 1 failures", "AS / tuning",
                 "AS on 2 and AS+ML on 2 of 16", "beta 0.5", "FAKE", "Adverse selection, 1 s"):
        assert part in text, part
    assert "nan" not in text.lower()
    for line in text.splitlines():
        if line.startswith("!["):
            assert (tmp_path / "out" / line.split("(")[1].rstrip(")")).exists()
    json.loads((tmp_path / "out" / "walkforward_report.json").read_text())
    assert r["arms"]["as"]["bp"]["maker_fees"] == pytest.approx(2.0)  # 0.2 per fill of 1000


def test_late_start_is_filled_with_zeros(tmp_path):
    _, runs = report.load(fake_run(tmp_path, 0.0, dates=DATES[:3]))
    p = runs[("primary", "as")].panel
    assert p[("BTCUSDT", DATES[0])].size == p[("ETHUSDT", DATES[0])].size == MINUTES
    assert np.all(p[("ETHUSDT", DATES[0])][:2] == 0)


def test_an_arm_without_trades_has_no_sharpe(tmp_path):
    r = report.write_report(fake_run(tmp_path, 0.0, ml_trades=False), tmp_path / "out")
    assert r["verdict"] == "none" and r["headline"]["sharpe"] is None and "never traded" in r["verdict_text"]


def comparison(lo, hi, up, down, pnl=1.0):
    return {"sharpe": {"baseline": 1.0, "candidate": 1.0 + (lo + hi) / 2, "delta": (lo + hi) / 2, "ci": (lo, hi)},
            "wilcoxon_p_up": up, "wilcoxon_p_down": down, "pnl_diff_per_symbol_day": pnl}


def test_the_claim_needs_both_tests():
    assert report.verdict(comparison(0.1, 2, 0.01, 0.99), RULE)[0] == "improvement"
    kind, text = report.verdict(comparison(0.1, 2, 0.2, 0.8), RULE)
    assert kind == "none" and "does not confirm" in text and "Not established" in text
    assert report.verdict(comparison(-1, 2, 0.01, 0.99), RULE)[0] == "none"
    assert report.verdict(comparison(-2, -0.1, 0.9, 0.2, -1), RULE)[0] == "none"
    assert "opposite signs" in report.verdict(comparison(0.1, 2, 0.01, 0.99, pnl=-1), RULE)[1]


def test_the_rule_comes_from_the_preregistration(tmp_path):
    """The same effect is not established under a limit that 8 dates can never reach (1/256)."""
    r = report.write_report(fake_run(tmp_path, 0.04, max_p=0.003), tmp_path / "out")
    assert r["headline"]["sharpe"]["ci"][0] > 0 and r["verdict"] == "none" and "Not established" in r["verdict_text"]
    assert "at most 0.003" in (tmp_path / "out" / "walkforward_report.md").read_text()
    assert r["headline"]["sharpe"]["n_resamples"] == 500


def test_unfinished_run_is_refused(tmp_path):
    with pytest.raises(SystemExit, match="finished"):
        report.write_report(tmp_path, tmp_path / "out")
