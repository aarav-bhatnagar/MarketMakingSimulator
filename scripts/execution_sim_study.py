"""Execution study in the full simulator (SPEC 5.1): does a signal lower the cost of a trade that must be made?

Policies: a cross at once; b rest at the touch, no signal (the baseline to beat); c = b with top-of-book imbalance;
d = b with the LightGBM 1 s forecast; e = d with the forecast moved by two hours (control).
Models were trained on 2024-12-01 and 2025-01-01. Settings are chosen on 2025-02-01 by mean cost and written to
selection.json; 2025-03-01 is then run once with them. Every policy gets the same budget: 12 common settings of
b without extras, then 12 of its own around the best of them.

    PYTHONPATH=python python scripts/execution_sim_study.py <study-dir> [--data ROOT] [--stage tune|all]

Resumable: a cell with an "ok" line in results.csv is not run again. <study-dir>/runs holds the mmsim runs.
"""
import argparse
import csv
import json
import re
import subprocess
import threading
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

import numpy as np
import pandas as pd

from mmml.ml.sigio import read_sig_any, write_sig_v2

ROOT = Path(__file__).resolve().parents[1]
MODEL_RUN = "20261214T193115Z_dev-lgbm-1s"
SYMBOLS, TUNE, TEST = ("BTCUSDT", "ETHUSDT"), 20250201, 20250301
DEADLINES, PRIMARY = (10, 30, 60), 30  # seconds; a new parent 10 s after each deadline
NEVER = 1e6
REPEG, GIVE_UP = (0.0, 0.5, 2.0, NEVER), (1 / 3, 2 / 3, 0.0)  # bp; share of the deadline, 0 = only at the deadline
STOP = (0.0, 1.0, 3.0, 6.0)  # bp
REPEG_FINE = {0.0: (0.0, 0.1, 0.25), 0.5: (0.25, 0.5, 1.0), 2.0: (1.0, 2.0, 4.0), NEVER: (4.0, 8.0, NEVER)}
CROSS_Q, WAIT_Q = (None, 0.9, 0.99), (None, 0.5, 0.8, 0.95)  # quantiles of |signal| on the tuning day; None = off
SHIFT = 72_000  # rows of 100 ms: two hours
BLOCK_US, RESAMPLES = 600_000_000, 10_000
FIELDS = ["cell", "arm", "symbol", "date", "deadline_s", "latency_us", "cancel_model", "cross_book", "settings", "status",
          "run_id", "cost_bp", "p95_bp", "started", "in_time", "maker_share"]
EVAL_ARMS = ("a", "b", "c", "d", "e", "e-d")  # e-d: the control with the settings of d


def base_grid():
    return [{"repeg_bps": r, "give_up": g, "stop_bps": 0.0} for r in REPEG for g in GIVE_UP]


def own_grid(arm, base, q=None):
    """The 12 settings of one policy around the common best one. q maps a quantile to a threshold."""
    if arm == "b":
        return [{**base, "repeg_bps": r, "stop_bps": s} for r in REPEG_FINE[base["repeg_bps"]] for s in STOP]
    return [{**base, "cross_at": q[c] if c else 0.0, "wait_at": q[w] if w else 0.0} for c in CROSS_Q for w in WAIT_Q]


def shifted(values, n=SHIFT):
    """The same values at other times: keeps their distribution and runs, not their timing."""
    assert len(values) > 2 * n
    return np.roll(values, n)


def paired_saving(ref, arm, seed=42, n=RESAMPLES):
    """Mean saving of arm against ref in bp over the parents both completed, 95% interval from 10-minute blocks."""
    m = ref[ref.complete == 1].merge(arm[arm.complete == 1], on="parent", suffixes=("", "_x"), validate="1:1")
    assert (m.arrival_ts_us == m.arrival_ts_us_x).all() and (m.side == m.side_x).all() and (m.qty_lots == m.qty_lots_x).all()
    d = m.cost_bps - m.cost_bps_x
    g = d.groupby(m.arrival_ts_us // BLOCK_US).agg(["sum", "count"]).to_numpy()
    i = np.random.default_rng(seed).integers(0, len(g), (n, len(g)))
    b = g[i].sum(1)
    lo, hi = np.percentile(b[:, 0] / b[:, 1], [2.5, 97.5])
    return {"saved_bp": d.mean(), "lo": lo, "hi": hi, "n": len(d), "blocks": len(g)}


class Study:
    def __init__(self, out, data):
        self.out, self.data, self.lock = Path(out), Path(data), threading.Lock()
        for d in ("runs", "sig", "configs"):
            (self.out / d).mkdir(parents=True, exist_ok=True)
        self.csv, self.done = self.out / "results.csv", {}
        if self.csv.exists():
            with open(self.csv, newline="") as f:
                self.done = {r["cell"]: r for r in csv.DictReader(f) if r["status"] == "ok"}

    def sig(self, sym, day, shift):
        kind = "val" if day == TUNE else "test"
        p = self.data / f"results/dev_runs/{MODEL_RUN}/sig_v2/{sym}/fold_{TEST}/{sym}_{day}.{kind}.sig"
        return self.out / "sig" / f"{sym}_{day}.shifted.sig" if shift else p

    def write_shifted(self, sym, day):  # before the workers start
        q = self.sig(sym, day, True)
        if not q.exists():
            meta, rec = read_sig_any(self.sig(sym, day, False))
            write_sig_v2(q, rec["ts_us"], shifted(rec["value"]), meta)

    def quantiles(self, sym, arm):
        """Thresholds from the tuning day only, after the warm-up."""
        if arm == "c":
            meta = json.loads((self.data / f"data/features/{sym}_{TUNE}.json").read_text())
            f = np.load(self.data / f"data/features/{sym}_{TUNE}.npy", mmap_mode="r")
            v = np.asarray(f[:, meta["columns"].index("obi_1")])
        else:
            v = read_sig_any(self.sig(sym, TUNE, False))[1]["value"].astype(float)
        v = v[18_000:]
        return {q: float(np.quantile(np.abs(v[np.isfinite(v)]), q)) for q in {*CROSS_Q, *WAIT_Q} - {None}}

    def run(self, cell, arm, sym, day, dl, s, latency_us=5000, cancel="uniform", book="before"):
        """One mmsim day. s: the settings of the policy."""
        if cell in self.done:
            return
        x = {"policy": "cross" if arm == "a" else "rest", "deadline_ms": dl * 1000, "interval_ms": (dl + 10) * 1000,
             "ack_latency_us": latency_us, "cross_book": book,
             "signal": {"a": "none", "b": "none", "c": "imbalance"}.get(arm, "forecast")}
        if arm != "a":
            x |= {k: v for k, v in s.items() if k != "give_up"} | {"give_up_ms": round(s["give_up"] * dl * 1000)}
        cfg = {"name": cell, "arm": "execution", "seed": 1, "exec": {
            "entry_latency_us": latency_us, "cancel_latency_us": latency_us, "cancel_model": cancel}, "execution": x}
        cp = self.out / "configs" / f"{cell}.json"
        cp.write_text(json.dumps(cfg, indent=1))
        cmd = [ROOT / "bin/release/mmsim.exe", cp, self.data / f"data/bin/{sym}_{day}.evt", "--out", self.out / "runs"]
        if x["signal"] == "forecast":
            cmd += ["--sig", self.sig(sym, day, arm.startswith("e"))]
        p = subprocess.run([str(c) for c in cmd], capture_output=True, text=True)
        row = {"cell": cell, "arm": arm, "symbol": sym, "date": day, "deadline_s": dl, "latency_us": latency_us,
               "cancel_model": cancel, "cross_book": book, "settings": json.dumps(s), "status": f"exit {p.returncode}"}
        if p.returncode == 0:
            d = Path(re.search(r"out=(.+)$", p.stdout.strip()).group(1))
            q = json.loads((d / "summary.json").read_text())["parents"]
            row |= {"status": "ok", "run_id": d.name, "cost_bp": q["mean_cost_bps"], "p95_bp": q["p95_cost_bps"],
                    "started": q["started"], "in_time": q["in_time"],
                    "maker_share": q["maker_lots"] / max(1, q["maker_lots"] + q["taker_lots"])}
        else:
            print(cell, p.returncode, p.stderr[-300:])
        with self.lock:
            new = not self.csv.exists()
            with open(self.csv, "a", newline="") as f:
                w = csv.DictWriter(f, FIELDS)
                if new:
                    w.writeheader()
                w.writerow(row)
            if row["status"] == "ok":
                self.done[cell] = row

    def many(self, jobs):
        with ThreadPoolExecutor(10) as ex:
            for f in [ex.submit(self.run, *j[:6], **(j[6] if len(j) > 6 else {})) for j in jobs]:
                f.result()
        assert all(j[0] in self.done for j in jobs), "some runs failed"

    def cost(self, cell):
        return float(self.done[cell]["cost_bp"])

    def tune(self):
        sel_path = self.out / "selection.json"
        if sel_path.exists():
            return json.loads(sel_path.read_text())
        for s in SYMBOLS:
            self.write_shifted(s, TUNE)
        keys = [(s, d) for d in (PRIMARY, 10, 60) for s in SYMBOLS]

        def cell(a, s, d, i):
            return f"tune-{a}-{d}s-{i:02d}-{s}"

        g0 = base_grid()
        self.many([(cell("base", s, d, i), "b", s, TUNE, d, v) for s, d in keys for i, v in enumerate(g0)])
        self.many([(cell("a", s, d, 0), "a", s, TUNE, d, {}) for s, d in keys])
        best = {k: min(range(len(g0)), key=lambda i: self.cost(cell("base", *k, i))) for k in keys}
        grids = {(a, s, d): own_grid(a, g0[best[s, d]], None if a == "b" else self.quantiles(s, a))
                 for s, d in keys for a in "bcde"}
        self.many([(cell(a, s, d, i), a, s, TUNE, d, v) for (a, s, d), g in grids.items() for i, v in enumerate(g)])
        sel = {}
        for (a, s, d), g in grids.items():
            i = min(range(len(g)), key=lambda i: self.cost(cell(a, s, d, i)))
            sel[f"{a}-{d}-{s}"] = {"settings": g[i], "cost_bp": self.cost(cell(a, s, d, i)), "n_settings": len(g0) + len(g),
                                  "base_cost_bp": self.cost(cell("base", s, d, best[s, d])),
                                  "cross_bp": self.cost(cell("a", s, d, 0))}
        sel_path.write_text(json.dumps(sel, indent=1))
        return sel

    def evaluate(self, sel):
        """2025-03-01, once per cell, with the frozen settings."""
        for s in SYMBOLS:
            self.write_shifted(s, TEST)
        variants = [("base", {}, DEADLINES), ("lat20", {"latency_us": 20_000}, (PRIMARY,)),
                    ("lat100", {"latency_us": 100_000}, (PRIMARY,)), ("front", {"cancel": "front"}, (PRIMARY,)),
                    ("back", {"cancel": "back"}, (PRIMARY,)), ("after", {"book": "after"}, (PRIMARY,))]
        cells = {(v, d, s, a): f"eval-{v}-{a}-{d}s-{s}" for v, _, dls in variants for d in dls for s in SYMBOLS for a in EVAL_ARMS}
        kw = {v: k for v, k, _ in variants}

        def settings(a, d, s):
            return {} if a == "a" else sel[f"{'d' if a == 'e-d' else a}-{d}-{s}"]["settings"]

        self.many([(c, a, s, TEST, d, settings(a, d, s), kw[v]) for (v, d, s, a), c in cells.items()])
        rows = []
        for v, d, s in dict.fromkeys(k[:3] for k in cells):
            P = {a: pd.read_csv(self.out / "runs" / self.done[cells[v, d, s, a]]["run_id"] / "parents.csv") for a in EVAL_ARMS}
            for a in EVAL_ARMS:
                p, r = P[a][P[a].qty_lots > 0], self.done[cells[v, d, s, a]]
                line = {"variant": v, "deadline_s": d, "symbol": s, "arm": a, "cost_bp": p.cost_bps.mean(),
                        "p95_bp": p.cost_bps.quantile(0.95), "in_time": p.in_time.mean(),
                        "maker_share": float(r["maker_share"]),
                        "mean_s": p.time_to_complete_us[p.complete == 1].mean() / 1e6, "run_id": r["run_id"]}
                for ref in {"a": "b", "b": "a", "d": "bc"}.get(a, "b"):
                    rows.append({**line, "against": ref, **paired_saving(P[ref], P[a])})
        r = pd.DataFrame(rows)
        r.to_csv(self.out / "evaluation.csv", index=False)
        m = r[(r.variant == "base") & (r.deadline_s == PRIMARY) & (r.against == "b")].set_index(["symbol", "arm"])
        verdict = {s: {"d_beats_b": bool(m.lo[s, "d"] > 0), "control_silent": bool(m.lo[s, "e"] <= 0 and m.lo[s, "e-d"] <= 0)}
                   for s in SYMBOLS}
        verdict["pass"] = all(all(x.values()) for x in verdict.values())
        (self.out / "verdict.json").write_text(json.dumps(verdict, indent=1))
        print(r.drop(columns="run_id").round(3).to_string())
        print(json.dumps(verdict))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("out", type=Path)
    ap.add_argument("--data", type=Path, default=ROOT, help="repository that holds data/ and results/dev_runs/")
    ap.add_argument("--stage", choices=("tune", "all"), default="all")
    a = ap.parse_args()
    st = Study(a.out.resolve(), a.data.resolve())
    sel = st.tune()
    for k, v in sel.items():
        print(k, round(v["cross_bp"], 3), round(v["base_cost_bp"], 3), round(v["cost_bp"], 3), v["settings"])
    if a.stage == "all":
        st.evaluate(sel)


if __name__ == "__main__":
    main()
