"""Quote a side only when a fill there is predicted to be good enough: simulation study, development days only.

For each evaluation day a model is trained on the plain AS fills of all earlier development days, and its
predictions gate the quotes in mmsim (SPEC 6). Controls: plain AS at the same width, the same model on
permuted labels (gated at the same quantiles of its own predictions), and plain AS widened until it has about
as many fills. Everything below was fixed before the first evaluation run; the hysteresis band was chosen from
how often the predictions of 2024-12-01's model cross the threshold on 2025-01-01.

A setting (horizon, share kept) passes if, for both symbols on both days, its net per unit traded is better
than that of all three controls in at least two of the three widths. It is judged at the 2 bp maker fee. At
0 bp the simulated orders and fills are the same, since no decision depends on the fee: those figures are
the 2 bp ones plus the maker fees, checked against real runs at the end.

    PYTHONPATH=python python scripts/fill_gate_study.py <main-tree> <out-dir> --exe bin/study/mmsim.exe

Resumable: finished cells in results.csv and finished signals are kept.
"""
import argparse, csv, hashlib, json, math, subprocess, sys, threading, time
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

import numpy as np
import pandas as pd

from mmml.ml import fill_quality as fq
from mmml.ml.featio import load_day
from mmml.ml.sigio import SigMeta, read_sig_v3, write_sig_v3

SYMBOLS = ("BTCUSDT", "ETHUSDT")
EVAL = {20250201: (20241201, 20250101), 20250301: (20241201, 20250101, 20250201)}  # day: training days
WIDTHS, HORIZONS, KEEPS = (1.0, 2.0, 3.0), (10, 60), (0.5, 0.2)
TRAIN_WIDTHS, GAMMA_BP = (0.5, 1.0, 2.0, 3.0), 0.1
BAND_SD, REDUCE_FRAC, SHUFFLE_SEED = 0.5, 0.5, 7
MATCH_TOL, MATCH_ABS, MATCH_RUNS, WORKERS = 0.10, 3, 6, 4
TRAIN_RUNS = "20261215T133048Z_tune-as1"
COLS = ["cell", "status", "arm", "symbol", "date", "extra_bps", "horizon_s", "keep", "fee_bp", "net", "fills", "notional",
        "net_bp", "maker_fees", "spread_capture", "inventory", "adverse_1s", "eod_exit", "withheld", "kept_to_reduce",
        "flips", "run_dir"]

ap = argparse.ArgumentParser()
ap.add_argument("main", type=Path)
ap.add_argument("out", type=Path)
ap.add_argument("--exe", type=Path, required=True)
A = ap.parse_args()
OUT, EXE, HERE = A.out.resolve(), A.exe.resolve(), Path(__file__).resolve().parents[1]
STUDY = A.main / "results/dev_runs" / TRAIN_RUNS
LOCK = threading.Lock()


def log(m):
    with LOCK, (OUT / "log.txt").open("a") as f:
        f.write(f"{time.strftime('%H:%M:%S')} {m}\n")


def sha(p):
    h = hashlib.sha256()
    with open(p, "rb") as f:
        while b := f.read(1 << 22):
            h.update(b)
    return h.hexdigest()


# ------------------------------------------------------------------ models and signals
def training_fills(sym, day, h):
    runs = pd.read_csv(STUDY / "results.csv")
    runs = runs[(runs.symbol == sym) & (runs.date == day) & (runs.gamma_bp == GAMMA_BP) & (runs.requote_bps == 0) & (runs.max_age_ms == 5000)]
    fd, parts = load_day(A.main / f"data/features/{sym}_{day}.npy"), []
    for w in TRAIN_WIDTHS:
        r = runs[runs.extra_bps == w]
        assert len(r) == 1, (sym, day, w)
        t = fq.fill_table(fd, fq.load_fills(STUDY / "runs" / r.run_id.iloc[0] / "fills.csv"), h)
        t["width"] = w
        parts.append(t)
    return pd.concat(parts, ignore_index=True)


def sig_name(sym, day, h, kind):
    return f"{sym}_{day}_h{h}_{kind}"


def make_signal(sym, day, h, kind):
    name = sig_name(sym, day, h, kind)
    info = OUT / "sig" / f"{name}.json"
    if info.exists():
        return json.loads(info.read_text())
    train_days = EVAL[day]
    assert max(train_days) < day
    tr = pd.concat([training_fills(sym, d, h) for d in train_days], ignore_index=True)
    seed = SHUFFLE_SEED if kind == "shuffled" else None
    model, cv = fq.train(tr, seed), fq.crossfit(tr, seed)
    text = model.model_to_string()
    (OUT / "models").mkdir(exist_ok=True)
    (OUT / "models" / f"{name}.txt").write_text(text, newline="\n")
    msha = hashlib.sha256(text.encode()).hexdigest()
    g = fq.predict_grid(model, load_day(A.main / f"data/features/{sym}_{day}.npy"))
    path = write_sig_v3(OUT / "sig" / f"{name}.sig", g.ts_us, g.mid_ticks, fq.DIST_BP, g.bid, g.ask,
                        SigMeta(day, sym, h * 1_000_000, 1000, f"fq_{name}"[:32], msha))
    d = {"name": name, "train_days": train_days, "n_train": len(tr), "model_sha256": msha, "sig_sha256": sha(path),
         "cv_ic": float(pd.Series(cv).corr(tr["y"], method="spearman")),
         "gates": {f"{w:g}": {f"{k:g}": fq.gate(cv[(tr.width == w).to_numpy()], k, BAND_SD) for k in KEEPS} for w in WIDTHS}}
    info.write_text(json.dumps(d, indent=1))
    log(f"signal {name}: {len(tr)} fills, cross-fitted IC {d['cv_ic']:.3f}")
    return d


# ------------------------------------------------------------------ runs
def simulate(arm, sym, day, x, h=0, keep=0.0, fee=2.0):
    cell = f"{arm}_{sym[:3]}{day}_x{x:.4g}_h{h}_k{keep:g}_f{fee:g}"
    with LOCK:
        if cell in ROWS:
            return ROWS[cell]
    cmd = [str(EXE), str(OUT / "config.json"), str(A.main / f"data/bin/{sym}_{day}.evt"), "--out", str(OUT / "runs"),
           "--name", cell, "--set", f"/as/extra_half_spread_bps={x!r}", "--set", f"/exec/maker_bps={fee!r}"]
    if arm in ("real", "shuffled"):
        n = sig_name(sym, day, h, arm)
        gate = {**SIGNALS[n]["gates"][f"{x:g}"][f"{keep:g}"], "reduce_frac": REDUCE_FRAC}
        cmd += ["--sig", str(OUT / "sig" / f"{n}.sig"), "--set", "/as/fill_gate=" + json.dumps(gate)]
    r = subprocess.run(cmd, capture_output=True, text=True)
    row = dict.fromkeys(COLS, "") | {"cell": cell, "arm": arm, "symbol": sym, "date": day, "extra_bps": x, "horizon_s": h,
                                     "keep": keep, "fee_bp": fee}
    if r.returncode:
        log(f"FAILED {cell}: exit {r.returncode} {(r.stderr or r.stdout)[-300:]}")
        return row | {"status": "failed"}
    d = max((OUT / "runs").glob(f"*_{cell}_{sym}_{day}"), key=lambda p: p.name)
    j = json.loads((d / "summary.json").read_text())
    p, g = j["pnl"], j.get("fill_gate", {})
    n2 = 2 * g.get("decisions_with_prediction", 0)
    row |= {"status": "ok", "net": p["net"], "fills": j["fills"], "notional": p["traded_notional"],
            "net_bp": p["net"] / p["traded_notional"] * 1e4 if p["traded_notional"] else math.nan, "maker_fees": p["maker_fees"],
            "spread_capture": p["spread_capture"], "inventory": p["inventory"], "adverse_1s": p["adverse_selection_1s"],
            "eod_exit": p["eod_exit_cost"], "run_dir": d.name,
            "withheld": (g["withheld_bid"] + g["withheld_ask"]) / n2 if n2 else "", "kept_to_reduce": g.get("kept_to_reduce", ""),
            "flips": g.get("flips", "")}
    with LOCK:
        ROWS[cell] = row
        new = not RESULTS.exists()
        with RESULTS.open("a", newline="") as f:
            w = csv.DictWriter(f, COLS)
            if new:
                w.writeheader()
            w.writerow(row)
    return row


def match(sym, day):
    """For every gated run of this symbol and day, the plain AS run with the closest number of fills."""
    plain = {x: simulate("plain", sym, day, x) for x in WIDTHS}
    out = {}
    for h in HORIZONS:
        for keep in KEEPS:
            for x in WIDTHS:
                want = simulate("real", sym, day, x, h, keep)["fills"]
                if not want:
                    continue
                tol = max(MATCH_ABS, MATCH_TOL * want)
                for n in range(MATCH_RUNS + 1):
                    best = min(plain.values(), key=lambda r: (abs(r["fills"] - want), r["extra_bps"]))
                    if abs(best["fills"] - want) <= tol or n == MATCH_RUNS:
                        break
                    lo = max((r for r in plain.values() if r["fills"] > want), key=lambda r: r["extra_bps"], default=None)
                    hi = min((r for r in plain.values() if r["fills"] < want), key=lambda r: r["extra_bps"], default=None)
                    if lo is None:  # more fills than plain AS at 1 bp: go narrower
                        new = hi["extra_bps"] / 2
                    elif hi is None:
                        new = lo["extra_bps"] + 2
                    else:  # fills fall roughly exponentially in the width
                        a, b = math.log(lo["fills"] + 1), math.log(hi["fills"] + 1)
                        f = min(0.9, max(0.1, (a - math.log(want + 1)) / (a - b)))
                        new = lo["extra_bps"] + f * (hi["extra_bps"] - lo["extra_bps"])
                    new = round(new, 3)
                    if new in plain:
                        break
                    row = simulate("plain", sym, day, new)
                    if row["status"] != "ok":
                        break
                    plain[new] = row
                best = min(plain.values(), key=lambda r: (abs(r["fills"] - want), r["extra_bps"]))
                out[sym, day, x, h, keep] = best["cell"], abs(best["fills"] - want) <= tol
    return out


# ------------------------------------------------------------------ checks and verdict
def audit(row):
    """Fills that the gate should have prevented, recomputed from the .sig: must be 0.

    The last decision that could have cancelled an order before its fill is at T < exch_ts - cancel latency.
    A fill exactly one latency after a decision may also be of an order that this decision placed, so there
    either decision may allow it.
    """
    f = fq.load_fills(OUT / "runs" / row["run_dir"] / "fills.csv")
    f = f[f.source != "liquidation"]
    n = sig_name(row["symbol"], row["date"], row["horizon_s"], row["arm"])
    _, nodes, rec = read_sig_v3(OUT / "sig" / f"{n}.sig")
    gate = SIGNALS[n]["gates"][f"{row['extra_bps']:g}"][f"{row['keep']:g}"]
    qmax = json.loads((OUT / "runs" / row["run_dir"] / "summary.json").read_text())["sizing"]["q_max_lots"]
    buy, px, exch = (f["side"] == "buy").to_numpy(), f["px_ticks"].to_numpy(float), f["exch_ts_us"].to_numpy()
    done, pos = f["local_ts_us"].to_numpy(), np.r_[0, f["position_after_lots"].to_numpy()]

    def blocked(T):
        i = np.minimum(np.searchsorted(rec["ts_us"], T - 100_000), len(rec) - 1)
        fresh, mid = rec["ts_us"][i] == T - 100_000, rec["mid_ticks"][i].astype(float)
        dist = np.where(buy, mid - px, px - mid) / px * 1e4
        pred = np.where(buy, fq.interpolate(nodes, rec["bid"][i], dist), fq.interpolate(nodes, rec["ask"][i], dist))
        q = pos[np.searchsorted(done, T, side="right")]  # position at T
        reducing = np.where(buy, -q, q) > REDUCE_FRAC * qmax
        return fresh & ~reducing & (pred < gate["min_net_bp"] - 1e-4), reducing

    last, reducing = blocked((exch - 5001) // 100_000 * 100_000)
    return int((last & blocked((exch - 5000) // 100_000 * 100_000)[0]).sum()), int(reducing.sum()), len(f)


def verdict(matched):
    rows, settings = [], []
    for h in HORIZONS:
        for keep in KEEPS:
            widths = []
            for x in WIDTHS:
                cells = []
                for day in EVAL:
                    for s in SYMBOLS:
                        m = ROWS[f"real_{s[:3]}{day}_x{x:.4g}_h{h}_k{keep:g}_f2"]
                        c, close = matched.get((s, day, x, h, keep), (None, False))
                        ctl = {"plain": ROWS[f"plain_{s[:3]}{day}_x{x:.4g}_h0_k0_f2"],
                               "shuffled": ROWS[f"shuffled_{s[:3]}{day}_x{x:.4g}_h{h}_k{keep:g}_f2"], "matched": ROWS.get(c)}
                        r = {"horizon_s": h, "keep": keep, "extra_bps": x, "date": day, "symbol": s, "net": m["net"],
                             "fills": m["fills"], "net_bp": m["net_bp"], "fills_matched": close}
                        for k, v in ctl.items():
                            r |= {f"{k}_{f}": v[f] if v else math.nan for f in ("extra_bps", "net", "fills", "net_bp")}
                            r[f"beats_{k}"] = bool(v) and bool(m["net_bp"] > v["net_bp"])
                        r["pass"] = all(r[f"beats_{k}"] for k in ctl)
                        rows.append(r)
                        cells.append(r["pass"])
                widths.append(all(cells))
            settings.append({"horizon_s": h, "keep": keep, "widths_passed": [x for x, w in zip(WIDTHS, widths) if w],
                             "pass": sum(widths) >= 2})
    pd.DataFrame(rows).to_csv(OUT / "comparison.csv", index=False)
    return settings


OUT.mkdir(parents=True, exist_ok=True)
(OUT / "sig").mkdir(exist_ok=True)
RESULTS, ROWS = OUT / "results.csv", {}
if RESULTS.exists():
    for r in csv.DictReader(RESULTS.open()):
        for k in ("extra_bps", "keep", "fee_bp", "net", "notional", "net_bp", "maker_fees"):
            r[k] = float(r[k])
        for k in ("date", "horizon_s", "fills"):
            r[k] = int(r[k])
        ROWS[r["cell"]] = r
if not (OUT / "study.json").exists():
    cfg = json.loads((HERE / "configs/as_default.json").read_text())
    for k in ("gamma", "requote_ticks", "extra_half_spread_ticks"):
        del cfg["as"][k]
    del cfg["fill_matched"]["max_extra_ticks"]
    cfg["as"] |= {"gamma_bp": GAMMA_BP, "requote_bps": 0.0}
    (OUT / "config.json").write_text(json.dumps(cfg, indent=2))
    inputs = [f"data/features/{s}_{d}.npy" for s in SYMBOLS for d in (20241201, *EVAL, 20250101)]
    git = subprocess.run(["git", "rev-parse", "HEAD"], capture_output=True, text=True, cwd=HERE).stdout.strip()
    dirty = bool(subprocess.run(["git", "status", "--porcelain"], capture_output=True, text=True, cwd=HERE).stdout)
    (OUT / "study.json").write_text(json.dumps({
        "git": git, "git_dirty": dirty, "exe_sha256": sha(EXE), "training_fills_from": TRAIN_RUNS,
        "training_results_sha256": sha(STUDY / "results.csv"), "inputs": {p: sha(A.main / p) for p in inputs},
        "evaluation_days": EVAL, "widths_bp": WIDTHS, "horizons_s": HORIZONS, "keep": KEEPS, "gamma_bp": GAMMA_BP,
        "band_sd": BAND_SD, "reduce_frac": REDUCE_FRAC, "shuffle_seed": SHUFFLE_SEED, "match_tolerance": MATCH_TOL,
        "distances_bp": fq.DIST_BP, "lag_us": fq.LAG_US, "label_fee_bp": fq.FEE_BP, "params": fq.PARAMS, "rounds": fq.ROUNDS}, indent=1))
log("started")
SIGNALS = {}
for s in SYMBOLS:
    for day in EVAL:
        for h in HORIZONS:
            for kind in ("real", "shuffled"):
                SIGNALS[sig_name(s, day, h, kind)] = make_signal(s, day, h, kind)
jobs = [("plain", s, d, x) for d in EVAL for x in WIDTHS for s in SYMBOLS]
jobs += [(k, s, d, x, h, keep) for d in EVAL for x in WIDTHS for h in HORIZONS for keep in KEEPS for k in ("real", "shuffled") for s in SYMBOLS]
with ThreadPoolExecutor(WORKERS) as ex:
    res = list(ex.map(lambda j: simulate(*j), jobs))
    if any(r["status"] != "ok" for r in res):
        log("stopped: some runs did not finish")
        sys.exit(1)
    log(f"{len(res)} runs done, matching fills")
    matched = {}
    for m in ex.map(lambda j: match(*j), [(s, d) for d in EVAL for s in SYMBOLS]):
        matched |= m
    checks = {r["cell"]: audit(r) for r in list(ROWS.values()) if r["arm"] in ("real", "shuffled") and r["fee_bp"] == 2}
    settings = verdict(matched)
    out = {"judged_at_fee_bp": 2, "settings": settings, "pass": any(s["pass"] for s in settings),
           "gate_audit": {"fills": sum(c[2] for c in checks.values()), "violations": sum(c[0] for c in checks.values()),
                          "kept_to_reduce": sum(c[1] for c in checks.values())}}
    (OUT / "verdict.json").write_text(json.dumps(out, indent=1))
    log("2 bp results complete")
    # 0 bp: real runs of a sample, against the 2 bp runs plus their maker fees.
    sample = [(a, s, 20250301, x, *hk, 0.0) for s in SYMBOLS for x in (1.0, 3.0) for a, hk in (("plain", (0, 0.0)), ("real", (60, 0.5)))]
    worst = 0.0
    for j, z in zip(sample, ex.map(lambda j: simulate(*j), sample)):
        b = simulate(*j[:-1])
        assert z["status"] == "ok" and z["fills"] == b["fills"] and z["maker_fees"] == 0
        worst = max(worst, abs(z["net"] - b["net"] - b["maker_fees"]))
    out["zero_fee_check"] = {"runs": len(sample), "largest_difference_usdt": worst}
    (OUT / "verdict.json").write_text(json.dumps(out, indent=1))
log(f"finished: {len(ROWS)} runs, pass={out['pass']}")
print(json.dumps(out))
