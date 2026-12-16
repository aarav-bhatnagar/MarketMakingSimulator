"""Report of a finished walk-forward evaluation (SPEC 8, M8).

    python -m mmml.report results/runs/<stamp>_walkforward [--out results/summary]

Writes walkforward_report.md, walkforward_report.json (the same numbers) and four charts. All
statistics come from ``mmml.stats``. Only a run with ``finished.json`` is accepted.

Decision rule for the one headline comparison, AS+ML against AS: an improvement (or a
deterioration) is claimed only when the studentized block-bootstrap interval of the Sharpe
difference excludes zero AND the exact one-sided Wilcoxon test on the daily PnL differences agrees.
The level, the Wilcoxon limit, the seed and the number of resamples come from the
pre-registration that the run was made under. Everything else is secondary, with Holm-adjusted p-values. A change of Sharpe is always
a difference: a percentage has no meaning when the baseline is negative.
"""

from __future__ import annotations

import argparse
import json
import math
import textwrap
from dataclasses import dataclass
from pathlib import Path

import numpy as np
import pandas as pd

from mmml import stats
from mmml.wf_adapter import Claim, Prereg, prediction_metrics
from mmml.ml.rundir import write_json

REPO = Path(__file__).resolve().parents[2]
ARMS = {"as": "AS", "as_ml": "AS+ML", "fill_matched": "Fill-matched AS", "flat": "Flat"}
FEE_KEYS = {"exec/maker_bps", "exec/taker_bps"}
LATENCY_KEYS = {"exec/entry_latency_us", "exec/cancel_latency_us", "exec/model_latency_us"}


# --- input ------------------------------------------------------------------------------

@dataclass
class Run:
    """One arm of one variant: its summaries and 1-min PnL changes by (symbol, date)."""
    records: dict[tuple[str, int], dict]
    summaries: dict[tuple[str, int], dict]
    minutes: dict[tuple[str, int], pd.DataFrame]  # index: minute; columns mid, liq, position
    panel: dict[tuple[str, int], np.ndarray]


def read_minutes(path: Path) -> pd.DataFrame:
    """1-min equity changes, indexed by the minute in which each interval ends."""
    d = pd.read_csv(path)
    minute = -(-d["ts_us"].to_numpy(np.int64) // 60_000_000)
    out = pd.DataFrame({"mid": np.diff(d["equity_mid"]), "liq": np.diff(d["equity_liq"]),
                        "position": d["position_lots"].to_numpy()[1:]}, index=minute[1:])
    return out.groupby(level=0).agg({"mid": "sum", "liq": "sum", "position": "last"})


def load(run_dir: Path) -> tuple[dict, dict[tuple[str, str], Run]]:
    """finished.json, and the runs keyed by (variant, arm). Symbols of one date get one common
    minute grid; a minute that a symbol does not have is a minute before its start, with no
    position, so its PnL is 0."""
    fin = Path(run_dir) / "finished.json"
    if not fin.exists():
        raise SystemExit(f"{run_dir} has no finished.json: only a finished evaluation is reported")
    info, runs = json.loads(fin.read_text()), {}
    for r in info["records"]:
        arm = r["strategy"] if r["arm"] == "as" else r["arm"]
        run = runs.setdefault((r["variant"], arm), Run({}, {}, {}, {}))
        key = (r["symbol"], int(r["test_day"]))
        run.records[key] = r
        if r["run"]:
            run.summaries[key] = json.loads((Path(run_dir) / r["run"] / "summary.json").read_text())
            run.minutes[key] = read_minutes(Path(run_dir) / r["run"] / "pnl_1min.csv")
    span: dict[int, tuple[int, int]] = {}
    for run in runs.values():
        for (_, d), m in run.minutes.items():
            lo, hi = span.get(d, (m.index[0], m.index[-1]))
            span[d] = min(lo, m.index[0]), max(hi, m.index[-1])
    for run in runs.values():
        run.panel = {k: m["mid"].reindex(range(span[k[1]][0], span[k[1]][1] + 1), fill_value=0.0).to_numpy()
                     for k, m in run.minutes.items()}
    return info, runs


# --- comparisons ------------------------------------------------------------------------

def _moves(panel: dict) -> bool:
    return bool(panel) and np.concatenate(list(panel.values())).std() > 0


def compare(a: dict, b: dict, rule: Claim) -> dict:
    """Candidate ``b`` against baseline ``a`` on the same days. The Sharpe part is None when an
    arm never traded, because its Sharpe ratio is not defined."""
    how = {"seed": rule.seed, "n_resamples": rule.n_resamples, "confidence": rule.level}
    down, up = (stats.daily_delta_test(x, y, **how) for x, y in ((b, a), (a, b)))
    out = {"pnl_diff_per_symbol_day": up.mean_delta, "wilcoxon_p_up": up.wilcoxon_p, "wilcoxon_p_down": down.wilcoxon_p,
           "day_cluster_ci": up.cluster_ci, "t_ci": up.t_ci, "n_dates": up.n_dates, "dates": up.dates,
           "daily": up.delta_per_date.tolist(), "sharpe": None}
    if _moves(a) and _moves(b):
        d = stats.sharpe_diff_ci(a, b, **how)
        out["sharpe"] = {"baseline": d.sharpe_baseline, "candidate": d.sharpe_candidate, "delta": d.delta,
                         "ci": d.ci_studentized, "ci_bca": d.ci_bca, "p_up": d.p_value, "block_length": d.block_length,
                         "n_resamples": d.n_resamples}
    return out


def verdict(c: dict, rule: Claim) -> tuple[str, str]:
    """(outcome, sentence) for the headline comparison. The outcome is improvement,
    deterioration or none."""
    s = c["sharpe"]
    if s is None:
        return "none", ("**No evidence of improvement.** At least one arm never traded on the test days, so the Sharpe "
                        "ratios cannot be compared.")
    lo, hi = s["ci"]
    ci = f"The {rule.level:.0%} interval of the Sharpe difference is {num(lo)} to {num(hi)}"
    if lo > 0 and c["wilcoxon_p_up"] <= rule.wilcoxon_max_p:
        kind, text = "improvement", (f"**Evidence of an improvement.** {ci}, above zero, and the day-level test "
                                     f"agrees (p = {c['wilcoxon_p_up']:.3f}).")
    elif hi < 0 and c["wilcoxon_p_down"] <= rule.wilcoxon_max_p:
        kind, text = "deterioration", (f"**Evidence of a deterioration.** {ci}, below zero, and the day-level "
                                       f"test agrees (p = {c['wilcoxon_p_down']:.3f} for a loss).")
    elif lo > 0:
        kind, text = "none", (f"**Not established: no evidence of improvement under the pre-registered rule.** {ci}, above zero, "
                              f"but the day-level test does not confirm it (p = {c['wilcoxon_p_up']:.3f}), and both are required.")
    elif hi < 0:
        kind, text = "none", (f"**No evidence of improvement.** {ci}, below zero; the day-level test does not "
                              f"confirm a deterioration (p = {c['wilcoxon_p_down']:.3f}).")
    else:
        kind, text = "none", (f"**No evidence of improvement.** {ci}, which includes zero. This does not show "
                              f"that the arms are equal: effects inside the interval remain possible.")
    if s["candidate"] < 0:
        text += (" Both Sharpe ratios are negative: both arms lose money, and a smaller loss is not a profit."
                 if s["baseline"] < 0 else " The AS+ML Sharpe ratio is negative: it loses money.")
    if s["delta"] * c["pnl_diff_per_symbol_day"] < 0:
        text += (f" The Sharpe and PnL differences have opposite signs ({signed(s['delta'])} against "
                 f"{signed(c['pnl_diff_per_symbol_day'])} USDT per symbol-day), so the Sharpe difference alone is misleading here.")
    return kind, text


def arm_stats(run: Run, rule: Claim) -> dict:
    """PnL decomposition, costs per unit traded, inventory and risk of one arm."""
    s = list(run.summaries.values())
    n = len(s)
    total = {k: sum(x["pnl"][k] for x in s) for k in
             ("net", "spread_capture", "inventory", "maker_fees", "eod_exit_cost", "adverse_selection_1s", "traded_notional")}
    q = [stats.inventory_stats(m["position"].to_numpy(), run.summaries[k]["sizing"]["q_max_lots"]) for k, m in run.minutes.items()]
    size = [x["sizing"]["order_size_lots"] for x in s]
    panel = run.panel
    out = {"symbol_days": n, "fills": sum(x["fills"] for x in s), "per_day": {k: v / n for k, v in total.items()},
           "bp": {k: v / total["traded_notional"] * 1e4 for k, v in total.items() if k != "traded_notional"}
           if total["traded_notional"] else None,
           "mean_abs_q_units": float(np.mean([x.mean_abs / u for x, u in zip(q, size)])) if min(size) else 0.0,
           "time_at_limit": float(np.mean([x.time_at_limit for x in q])),
           "max_drawdown": stats.max_drawdown(by_date(panel)).max_drawdown,
           "days_positive": sum(x["pnl"]["net"] > 0 for x in s), "sharpe": None}
    if _moves(panel):
        ci = stats.sharpe_ci(panel, seed=rule.seed, n_resamples=rule.n_resamples, confidence=rule.level)
        liq = [m["liq"].to_numpy() for m in run.minutes.values()]
        out["sharpe"] = {"value": ci.sharpe, "ci": ci.ci_percentile, "ci_bca": ci.ci_bca,
                         "lo_adjusted": stats.sharpe_lo_adjusted([panel[k] for k in sorted(panel, key=lambda k: k[::-1])]).sharpe_adjusted,
                         "marked_at_exit_price": stats.sharpe(liq)}
    return out


def by_date(panel: dict) -> list[np.ndarray]:
    """One series per date: the sum over its symbols."""
    return [sum(x for (_, d), x in panel.items() if d == date) for date in sorted({d for _, d in panel})]


def _flat(x: dict, at: str = "") -> dict:
    out = {}
    for k, v in x.items():
        out |= _flat(v, f"{at}{k}/") if isinstance(v, dict) else {at + k: v}
    return out


def ablation_group(ab: dict) -> str:
    keys = set(_flat(ab.get("config", {})))
    if ab.get("selection", "primary") == "primary" and keys:
        for group, allowed in (("fees", FEE_KEYS), ("latency", LATENCY_KEYS), ("seed", {"seed"})):
            if keys <= allowed:
                return group
    return "model"


def analyse(run_dir: Path) -> dict:
    info, runs = load(run_dir)
    pre, rule, base, ml = info["prereg"], Prereg(info["prereg"]).claim, runs[("primary", "as")], runs[("primary", "as_ml")]
    res = {"run_id": info["run_id"], "prereg_sha256": info["prereg_sha256"], "git_commit": info.get("git_commit"),
           "note": pre.get("note"), "horizon_us": pre["horizon_us"], "min_fills_per_day": info["min_fills_per_day"],
           "adverse_horizon_ms": pre["primary_config"].get("adverse_horizon_ms", 1000),
           "base_exec": pre["primary_config"]["exec"], "dev_trials": pre["dev_trials"],
           "claim": {"level": rule.level, "wilcoxon_max_p": rule.wilcoxon_max_p, "seed": rule.seed, "n_resamples": rule.n_resamples},
           "test_day_uses": info["test_day_uses"], "test_day_repeats": info["test_day_repeats"],
           "symbols": sorted({s for s, _ in base.panel}), "dates": sorted({d for _, d in base.panel})}
    res["headline"] = compare(base.panel, ml.panel, rule)
    res["verdict"], res["verdict_text"] = verdict(res["headline"], rule)
    res["arms"] = {a: arm_stats(runs[("primary", a)], rule) for a in ARMS if runs.get(("primary", a)) and runs[("primary", a)].summaries}

    res["by_symbol"] = {}
    for s in res["symbols"]:
        a, b = ({k: v for k, v in r.panel.items() if k[0] == s} for r in (base, ml))
        res["by_symbol"][s] = compare(a, b, rule)

    fm = runs.get(("primary", "fill_matched"))
    matched = [k for k, r in fm.records.items() if r["matched"]] if fm else []
    res["fill_matched"] = {"days": len(fm.records) if fm else 0, "matched": len(matched), "comparison": None}
    if len({d for _, d in matched}) >= 3:
        res["fill_matched"]["comparison"] = compare({k: fm.panel[k] for k in matched}, {k: ml.panel[k] for k in matched}, rule)

    rows = []
    for name, ab in pre.get("ablations", {}).items():
        a, b = runs[(name, "as")], runs[(name, "as_ml")]
        c = compare(a.panel, b.panel, rule)
        n = len(a.summaries)
        rows.append({"name": name, "group": ablation_group(ab), "change": _flat(ab.get("config", {})),
                     "horizon_us": ab.get("horizon_us", pre["horizon_us"]), "comparison": c,
                     "net": {k: sum(x["pnl"]["net"] for x in r.summaries.values()) / n for k, r in (("as", a), ("as_ml", b))},
                     "floor_not_met": _floor_misses(a, b)})
    if rows:  # every listed ablation counts, also one whose Sharpe is not defined
        p = [r["comparison"]["sharpe"]["p_up"] if r["comparison"]["sharpe"] else 1.0 for r in rows]
        for r, x in zip(rows, stats.holm(p)[0]):
            r["p_holm"] = float(x)
    res["ablations"] = rows

    res["floor_not_met"] = _floor_misses(base, ml)
    res["folds"] = []
    for k in sorted(base.records, key=lambda k: (k[1], k[0])):
        a, b = base.records[k], ml.records[k]
        m = prediction_metrics(Path(run_dir) / b["fold_json"]) if b.get("fold_json") else None
        res["folds"].append({"symbol": k[0], "test_day": k[1], "ic": m and m.get("ic"), "r2_oos": m and m.get("r2_oos"),
                             **{arm: {**r["chosen"], "fills": x.summaries[k]["fills"], "net": x.summaries[k]["pnl"]["net"]}
                                for arm, r, x in (("as", a, base), ("as_ml", b, ml))}})
    return res


def _floor_misses(a: Run, b: Run) -> dict:
    return {arm: sum(not r["chosen"]["floor_met"] for r in x.records.values()) for arm, x in (("as", a), ("as_ml", b))}


# --- text -------------------------------------------------------------------------------

def num(x: float | None, d: int = 2) -> str:
    if x is None or not math.isfinite(x):
        return "n/a"
    return f"{x:,.{d}f}" if round(x, d) else f"{0:.{d}f}"


def signed(x: float | None, d: int = 2) -> str:
    t = num(x, d)
    return f"+{t}" if x is not None and x > 0 and t != "n/a" else t


def interval(ci, d: int = 2) -> str:
    return f"{num(ci[0], d)} to {num(ci[1], d)}"


def pval(p: float | None) -> str:
    return "n/a" if p is None else "< 0.001" if p < 0.001 else f"{p:.3f}"


def duration(us: int) -> str:
    return f"{us / 1e6:g} s" if us >= 1_000_000 else f"{us / 1e3:g} ms"


def table(head: list[str], rows: list[list[str]], left: int = 1) -> list[str]:
    out = ["| " + " | ".join(head) + " |", "|" + "---|" * left + "---:|" * (len(head) - left)]
    return [*out, *("| " + " | ".join(r) + " |" for r in rows), ""]


def setting(p: dict) -> str:
    names = {"extra_half_spread_bps": "extra {} bp", "extra_half_spread_ticks": "extra {} ticks", "gamma_bp": "gamma {}/bp",
             "gamma": "gamma {}", "requote_bps": "requote {} bp", "requote_ticks": "requote {} ticks", "alpha": "alpha {}",
             "beta": "beta {}"}
    return ", ".join(t.format(f"{p[k]:g}") for k, t in names.items() if p.get(k) or (k in p and k.startswith(("extra", "gamma"))))


def _ablation_cells(r: dict) -> list[str]:
    s = r["comparison"]["sharpe"]
    return [num(r["net"]["as"], 1), num(r["net"]["as_ml"], 1),
            *([num(s["baseline"]), num(s["candidate"]), signed(s["delta"]), interval(s["ci"]), pval(r.get("p_holm"))] if s
              else ["n/a"] * 5)]


def markdown(r: dict, images: dict[str, str]) -> str:
    h, sh, arms = r["headline"], r["headline"]["sharpe"], r["arms"]
    ci = f"{r['claim']['level']:.0%} CI"
    n = arms["as"]["symbol_days"]
    out = ["# Walk-forward evaluation: AS against AS+ML", ""]
    if r["note"]:
        out += [f"**Note in the pre-registration:** {r['note']}", ""]
    out += [f"Run `{r['run_id']}`, pre-registration `{r['prereg_sha256'][:12]}`, commit `{(r['git_commit'] or 'unknown')[:8]}`. "
            f"{n} symbol-days on {len(r['dates'])} test dates ({', '.join(r['symbols'])}), {duration(r['horizon_us'])} label "
            f"horizon. PnL is in USDT, net of fees.", "", "## Result", "", r["verdict_text"], ""]

    def sharpe_cells(a):
        s = arms[a]["sharpe"]
        return [num(s["value"]), interval(s["ci"]), num(s["lo_adjusted"]), num(s["marked_at_exit_price"])] if s else ["n/a"] * 4
    out += table(["Arm", "Sharpe", ci, "Lo-adjusted", "Marked at exit price", "Net per symbol-day", "Days > 0", "Max drawdown"],
                 [[ARMS[a], *sharpe_cells(a), num(x["per_day"]["net"]), f"{x['days_positive']}/{x['symbol_days']}",
                   num(x["max_drawdown"], 1)] for a, x in arms.items()])
    rows = [["Sharpe difference (block bootstrap, studentized)", signed(sh["delta"]), interval(sh["ci"]), pval(sh["p_up"])]] if sh else []
    rows += [["Net PnL per symbol-day, difference (Wilcoxon on dates)", signed(h["pnl_diff_per_symbol_day"]),
              interval(h["t_ci"]) + " (t)", pval(h["wilcoxon_p_up"])]]
    for s, c in r["by_symbol"].items():
        if c["sharpe"]:
            rows.append([f"{s} only, Sharpe difference (descriptive)", signed(c["sharpe"]["delta"]), interval(c["sharpe"]["ci"]), "not tested"])
    out += table(["AS+ML minus AS", "Estimate", ci, "One-sided p"], rows)
    out += [f"An improvement is claimed only if the bootstrap interval lies above zero and the Wilcoxon p-value is at most "
            f"{r['claim']['wilcoxon_max_p']:g}. "
            "Sharpe changes are differences, never percentages, because a ratio of negative numbers has no meaning."
            + (f" Bootstrap: {sh['n_resamples']:,} paired resamples, mean block {sh['block_length']:.1f} min, dates resampled "
               f"jointly for all symbols." if sh else ""), "",
            f"![Cumulative net PnL]({images['cumulative']})", "", f"![Daily differences]({images['daily']})", ""]

    keys = (("spread_capture", "Spread capture"), ("inventory", "Inventory"), ("maker_fees", "Maker fees"),
            ("eod_exit_cost", "Exit cost"), ("net", "Net"))
    traded = {a: x for a, x in arms.items() if x["bp"]}
    out += ["## Where the PnL comes from", ""]
    out += table(["USDT per symbol-day", *(t for _, t in keys), "Fills", "Notional traded"],
                 [[ARMS[a], *(num(x["per_day"][k], 1) for k, _ in keys), num(x["fills"] / x["symbol_days"], 0),
                   num(x["per_day"]["traded_notional"], 0)] for a, x in arms.items()])
    adv = f"Adverse selection, {duration(r['adverse_horizon_ms'] * 1000)}"
    out += table(["Per unit traded (bp of notional)", "Spread capture", adv, "Inventory", "Maker fees", "Net", "Mean position (orders)", "Time at limit"],
                 [[ARMS[a], *(num(x["bp"][k]) for k in ("spread_capture", "adverse_selection_1s", "inventory", "maker_fees", "net")),
                   num(x["mean_abs_q_units"]), f"{100 * x['time_at_limit']:.1f}%"] for a, x in traded.items()])
    out += ["Net = spread capture + inventory - maker fees - exit cost. Adverse selection is the mid move after a fill; it is "
            "part of inventory, not a further term. All fills are passive except the end-of-day exit.", "",
            f"![PnL per unit traded]({images['decomposition']})", ""]
    fm = r["fill_matched"]
    if fm["days"]:
        c = fm["comparison"]
        text = (f"**Same number of fills.** Fill-matched AS reached the AS+ML fill count on {fm['matched']} of {fm['days']} "
                f"symbol-days; the others are not valid controls.")
        if c:
            text += f" On the matched days AS+ML minus fill-matched AS is {signed(c['pnl_diff_per_symbol_day'])} USDT per symbol-day"
            text += f", Sharpe difference {signed(c['sharpe']['delta'])} ({interval(c['sharpe']['ci'])})." if c["sharpe"] else "."
        out += [text, ""]

    if r["ablations"]:
        base = {"net": {a: arms[a]["per_day"]["net"] for a in ("as", "as_ml")}, "comparison": h}
        out += ["## Ablations, fees and latency (secondary)", "",
                "Differences are AS+ML minus AS inside each row. p-values are one-sided and Holm-adjusted over all rows "
                "below except the primary. Net is USDT per symbol-day.", ""]
        e = r["base_exec"]
        for group, title, value in (
                ("model", "Model and strategy", None),
                ("fees", "Fees", lambda x: f"maker {x['maker_bps']:g} bp, taker {x['taker_bps']:g} bp"),
                ("latency", "Latency", lambda x: f"entry {duration(x['entry_latency_us'])}, cancel {duration(x['cancel_latency_us'])}, "
                                                 f"model {duration(x['model_latency_us'])}"),
                ("seed", "Simulator seed", None)):
            rows = [a for a in r["ablations"] if a["group"] == group]
            if not rows:
                continue
            cells = [["primary" + (f": {value(e)}" if value else ""), *_ablation_cells(base)[:-1], "primary"]]
            for a in rows:
                x = {**e, **{k.removeprefix("exec/"): v for k, v in a["change"].items()}}
                changes = [f"{k} = {v}" for k, v in a["change"].items()]
                if a["horizon_us"] != r["horizon_us"]:
                    changes.append(f"{duration(a['horizon_us'])} horizon")
                text = value(x) if value else ", ".join(changes)
                label = a["name"] + (f": {text}" if text else "")
                cells.append([label, *_ablation_cells(a)])
            out += [f"### {title}", "", *table(["Variant", "AS net/day", "AS+ML net/day", "AS Sharpe", "AS+ML Sharpe",
                                                      "Difference", ci, "Holm p"], cells)]
        out += [f"![Sharpe differences of all variants]({images['variants']})", ""]

    miss = r["floor_not_met"]
    out += ["## Settings chosen on the validation days", "",
            f"Highest net PnL per minute with at least {r['min_fills_per_day']} fills. Where no setting reached the floor, the one "
            f"with the most fills was taken (marked *): AS on {miss['as']} and AS+ML on {miss['as_ml']} of {n} symbol-days.", ""]
    out += table(["Test day", "AS", "AS+ML", "AS net", "AS+ML net", "AS fills", "AS+ML fills", "IC", "R2"],
                 [[f"{f['symbol']} {f['test_day']}", *(setting(f[a]["setting"]) + ("" if f[a]["floor_met"] else " *") for a in ("as", "as_ml")),
                   *(num(f[a]["net"], 1) for a in ("as", "as_ml")), *(num(f[a]["fills"], 0) for a in ("as", "as_ml")),
                   num(f["ic"], 3), num(f["r2_oos"], 4)] for f in r["folds"]], left=3)
    out += ["## How much was tried", "",
            f"- Test days: {r['test_day_uses']} logged simulations in the test ledger, of which {r['test_day_repeats']} repeats."]
    trials = r["dev_trials"]
    out += [f"- Development days: {len(trials)} trials with {sum(x['n_runs'] for x in trials):,} runs, "
            f"{sum(len(x['failures']) for x in trials)} failures, as listed in the pre-registration:", ""]
    out += table(["Trial", "Purpose", "Days", "Runs", "Failures"],
                 [[f"`{x['run_id']}`", x["purpose"].replace("|", "/"), str(len(x["days"])), f"{x['n_runs']:,}", str(len(x["failures"]))]
                  for x in trials], left=2)
    return "\n".join(out) + "\n"


# --- charts -----------------------------------------------------------------------------

COLOR = {"as": "#257de0", "as_ml": "#f47230", "fill_matched": "#00b894"}
INK, MUTED, GRID, AXIS = "#191919", "#666666", "#e7e7e7", "#c2c2c2"


def charts(r: dict, out: Path) -> dict[str, str]:
    import matplotlib
    matplotlib.use("Agg")
    import matplotlib.pyplot as plt
    plt.rcParams.update({"font.size": 9, "text.color": INK, "axes.labelcolor": MUTED, "axes.edgecolor": AXIS,
                         "xtick.color": MUTED, "ytick.color": MUTED, "axes.spines.top": False, "axes.spines.right": False,
                         "axes.axisbelow": True})

    def save(fig, name: str, title: str) -> str:
        fig.suptitle(title, x=0.01, ha="left", fontsize=11)
        fig.text(0.01, 0.01, f"Run {r['run_id']}" + (f". {textwrap.shorten(r['note'], 90, placeholder=" ...")}" if r["note"] else ""), fontsize=7, color=MUTED)
        fig.tight_layout(rect=(0, 0.03, 1, 0.97))
        fig.savefig(out / f"walkforward_{name}.png", dpi=140)
        plt.close(fig)
        return f"walkforward_{name}.png"

    dates = [f"{d // 10000}-{d // 100 % 100:02d}-{d % 100:02d}" for d in r["dates"]]
    x, names = np.arange(len(dates)), {}
    fig, ax = plt.subplots(figsize=(8, 3.6))
    for a in ("as", "as_ml"):
        day = [sum(f[a]["net"] for f in r["folds"] if f["test_day"] == d) for d in r["dates"]]
        ax.plot(x, np.cumsum(day), "-o", color=COLOR[a], lw=2, ms=6, mec="white", mew=1, label=ARMS[a])
    ax.axhline(0, color=AXIS, lw=1)
    ax.set_xticks(x, dates)
    ax.set_ylabel("USDT, all symbols")
    ax.grid(axis="y", color=GRID, lw=0.7)
    ax.legend(frameon=False)
    names["cumulative"] = save(fig, "cumulative", "Cumulative net PnL over the test dates")

    fig, ax = plt.subplots(figsize=(8, 3.4))
    ax.bar(x, r["headline"]["daily"], width=0.35, color=COLOR["as"])
    mean = r["headline"]["pnl_diff_per_symbol_day"]
    ax.axhline(0, color=AXIS, lw=1)
    ax.axhline(mean, color=MUTED, lw=1.5, ls=(0, (6, 4)), label=f"Mean {signed(mean)}")
    ax.set_xticks(x, dates)
    ax.set_ylabel("USDT per symbol-day")
    ax.grid(axis="y", color=GRID, lw=0.7)
    ax.legend(frameon=False)
    names["daily"] = save(fig, "daily_difference", "AS+ML minus AS, net PnL by test date")

    parts = (("spread_capture", 1, "Spread capture"), ("inventory", 1, "Inventory"), ("maker_fees", -1, "Maker fees"),
             ("eod_exit_cost", -1, "Exit cost"), ("net", 1, "Net"))
    shown = [a for a in COLOR if a in r["arms"] and r["arms"][a]["bp"]]
    fig, ax = plt.subplots(figsize=(8, 3.6))
    for i, a in enumerate(shown):
        ax.bar(np.arange(len(parts)) + (i - (len(shown) - 1) / 2) * 0.24, [s * r["arms"][a]["bp"][k] for k, s, _ in parts], width=0.22,
               color=COLOR[a], label=ARMS[a])
    ax.axhline(0, color=AXIS, lw=1)
    ax.set_xticks(np.arange(len(parts)), [t for *_, t in parts])
    ax.set_ylabel("bp of traded notional")
    ax.grid(axis="y", color=GRID, lw=0.7)
    if shown:
        ax.legend(frameon=False)
    names["decomposition"] = save(fig, "decomposition", "PnL per unit traded")

    rows = [("primary", r["headline"]["sharpe"])] + [(a["name"], a["comparison"]["sharpe"]) for a in r["ablations"]]
    rows = [(n, s) for n, s in rows if s]
    if r["ablations"] and rows:
        fig, ax = plt.subplots(figsize=(8, 1.4 + 0.32 * len(rows)))
        for i, (name, s) in enumerate(rows):
            c = COLOR["as_ml"] if name == "primary" else MUTED
            ax.plot(s["ci"], [i, i], color=c, lw=2, solid_capstyle="round")
            ax.plot(s["delta"], i, "o", color=c, ms=7, mec="white", mew=1)
        ax.axvline(0, color=AXIS, lw=1)
        ax.set_yticks(range(len(rows)), [n for n, _ in rows])
        ax.invert_yaxis()
        ax.set_xlabel(f"Sharpe difference, {r['claim']['level']:.0%} interval (not adjusted for the number of variants)")
        ax.grid(axis="x", color=GRID, lw=0.7)
        names["variants"] = save(fig, "variants", "AS+ML minus AS in every variant")
    return names | ({} if "variants" in names else {"variants": ""})


def write_report(run_dir: Path, out: Path) -> dict:
    r = analyse(Path(run_dir).resolve())
    out = Path(out)
    out.mkdir(parents=True, exist_ok=True)
    md = markdown(r, charts(r, out))
    (out / "walkforward_report.md").write_text(md, encoding="utf-8", newline="\n")
    write_json(out / "walkforward_report.json", _finite(r))
    return r


def _finite(x):
    """JSON has no NaN."""
    if isinstance(x, dict):
        return {str(k): _finite(v) for k, v in x.items()}
    if isinstance(x, (list, tuple)):
        return [_finite(v) for v in x]
    return None if isinstance(x, (float, np.floating)) and not math.isfinite(x) else x


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(prog="mmml.report", description=__doc__.split("\n")[0])
    ap.add_argument("run_dir", type=Path)
    ap.add_argument("--out", type=Path, default=REPO / "results" / "summary")
    a = ap.parse_args(argv)
    r = write_report(a.run_dir, a.out)
    print(r["verdict_text"])
    print(a.out / "walkforward_report.md")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
