"""Exports logged runs to ``site/public/data/`` for the Evaluation page (SPEC §10, M10).

    .venv\\Scripts\\python -m mmml.export_site        # PYTHONPATH=python, from the repo root

Output. The types are in ``site/src/data/types.ts``; ``site/scripts/check-results.mjs`` checks every
field in the site build and refuses unknown ones. Change the three together.

- ``results.json``: ``studies`` (parameter grids), ``comparisons`` (AS vs AS+ML with intervals),
  ``ablations`` and ``bench``. Every entry has a run ID, and all but ``bench`` have a ``stage``.
- ``series/<study>_<symbol>.json``: cumulative net PnL for each setting and day, loaded on demand.

Adding results:

- another grid in the format of ``mmml.tune``: add its directory to ``STUDIES``;
- anything else: write ``results/summary/site_<name>.json`` with any of the keys ``comparisons``,
  ``ablations`` and ``bench``, each a list in the schema of ``types.ts``. It is merged at the next export.

Publication rules (data licence): charts and statistics only. Time series have points at least 10
minutes apart. Prices, quotes, fills, events and models are never exported, so fields are copied by
name and nothing is passed through.
"""
from __future__ import annotations

import argparse
import csv
import json
import math
import sys
from pathlib import Path

from mmml.ml.splits import DEV_DATES, DEV_SYMBOLS

SCHEMA_VERSION = 2  # RESULTS_SCHEMA_VERSION in types.ts
MIN_STEP_MIN = 10
FILL_FLOOR = 100  # mmml.tune.MIN_FILLS_PER_DAY, the floor used in results/summary/dev_tuning_as.md
REPO = Path(__file__).resolve().parents[2]
PARTS = ("net", "spread_capture", "inventory", "maker_fees", "eod_exit")

# (id, directory under results/, stage)
STUDIES = [("as1", "dev_runs/20261215T133048Z_tune-as1", "development")]


def iso(date: int | str) -> str:
    d = str(date)
    return f"{d[:4]}-{d[4:6]}-{d[6:]}"


def check_stage(stage: str, symbol: str, date: str) -> None:
    """A development day may not be published as a test day, nor the reverse."""
    if stage not in ("development", "test"):
        raise ValueError(f"unknown stage {stage!r}")
    dev = symbol in DEV_SYMBOLS and int(date.replace("-", "")) in DEV_DATES
    if dev != (stage == "development"):
        raise ValueError(f"{symbol} {date} does not belong to stage {stage}")


def downsample(path: Path) -> tuple[list[int], list[float]]:
    """Minutes since scoring started and cumulative net PnL, every 10 minutes and at the end of the
    day. A grid point closer than 10 minutes to the end is left out."""
    with path.open(newline="") as f:
        rows = [(int(r["ts_us"]), float(r["equity_mid"])) for r in csv.DictReader(f)]
    t0 = rows[0][0]
    end_t, end_v = (rows[-1][0] - t0) / 60e6, rows[-1][1]
    step = MIN_STEP_MIN * 60_000_000
    t, v = [], []
    for ts, eq in rows[:-1]:
        if (ts - t0) % step == 0 and round(end_t) - (ts - t0) // 60_000_000 >= MIN_STEP_MIN:
            t.append((ts - t0) // 60_000_000)
            v.append(round(eq, 2))
    t.append(round(end_t))
    v.append(round(end_v, 2))
    return t, v


def export_study(study_id: str, d: Path, stage: str) -> tuple[dict, dict[str, dict]]:
    """One grid: the entry for results.json and one series file per symbol."""
    spec = json.loads((d / "study.json").read_text(encoding="utf-8"))
    with (d / "results.csv").open(newline="") as f:
        rows = list(csv.DictReader(f))
    bad = [r for r in rows if r["status"] != "ok"]
    if bad:
        raise ValueError(f"{d.name}: {len(bad)} failed runs, first {bad[0]['run_id']}")
    symbols = sorted({r["symbol"] for r in rows})
    dates = sorted({r["date"] for r in rows})
    cells: dict[tuple[str, str], dict] = {}
    raw: dict[tuple[str, str], list[dict]] = {}
    series = {s: {"schema_version": SCHEMA_VERSION, "run_id": d.name, "stage": stage, "symbol": s,
                  "days": [], "cum_pnl": {}} for s in symbols}
    execs = set()
    for r in sorted(rows, key=lambda r: (r["symbol"], float(r["max_age_ms"]), float(r["requote_bps"]),
                                         float(r["gamma_bp"]), float(r["extra_bps"]), r["date"])):
        sym, cell, date = r["symbol"], r["cell"], iso(r["date"])
        check_stage(stage, sym, date)
        run = d / "runs" / r["run_id"]
        meta = json.loads((run / "meta.json").read_text(encoding="utf-8"))
        cfg = json.loads((run / "config.json").read_text(encoding="utf-8"))
        if meta["test_day"] != (stage == "test"):
            raise ValueError(f"{r['run_id']}: test_day={meta['test_day']} in stage {stage}")
        ex = cfg["exec"]
        execs.add((ex["maker_bps"], ex["taker_bps"], ex["entry_latency_us"] / 1000))
        p = {k: float(r[k]) for k in PARTS}
        if abs(p["spread_capture"] + p["inventory"] - p["maker_fees"] - p["eod_exit"] - p["net"]) > 1e-6:
            raise ValueError(f"{r['run_id']}: the breakdown does not add up to net PnL")
        t, v = downsample(run / "pnl_1min.csv")
        if abs(v[-1] - p["net"]) > 0.011:
            raise ValueError(f"{r['run_id']}: the series ends at {v[-1]}, net is {p['net']}")
        s = series[sym]
        known = {x["date"]: x["t_min"] for x in s["days"]}
        if date not in known:
            s["days"].append({"date": date, "t_min": t})
        elif known[date] != t:
            raise ValueError(f"{r['run_id']}: other sample times than the other settings of that day")
        s["cum_pnl"].setdefault(cell, []).append(v)
        raw.setdefault((sym, cell), []).append(p | {"fills": int(r["fills"])})
        c = cells.setdefault((sym, cell), {
            "symbol": sym, "cell": cell, "width_bps": float(r["extra_bps"]), "gamma_per_bp": float(r["gamma_bp"]),
            "requote_bps": float(r["requote_bps"]), "max_age_s": float(r["max_age_ms"]) / 1000, "days": []})
        c["days"].append({"date": date, "net": round(p["net"], 4), "fills": int(r["fills"])})
    if len(execs) != 1:
        raise ValueError(f"{d.name}: the runs do not share fees and latency: {execs}")
    for key, c in cells.items():
        if [x["date"] for x in c["days"]] != [iso(x) for x in dates]:
            raise ValueError(f"{d.name}: {key} does not cover every day once")
        q = raw[key]
        c["mean"] = {k: round(math.fsum(x[k] for x in q) / len(q), 4) for k in (*PARTS, "fills")}
        c["min_fills"] = min(x["fills"] for x in q)
    maker, taker, latency = execs.pop()
    entry = {
        "id": study_id, "run_id": d.name, "stage": stage, "git_commit": spec["git"]["commit"],
        "git_dirty": spec["git"]["dirty"], "runs": len(rows), "symbols": symbols, "dates": [iso(x) for x in dates],
        "maker_bps": maker, "taker_bps": taker, "latency_ms": latency, "fill_floor": FILL_FLOOR,
        "cells": list(cells.values()), "series": {s: f"series/{study_id}_{s}.json" for s in symbols},
    }
    return entry, {entry["series"][s]: x for s, x in series.items()}


def merge_fragment(results: dict, path: Path) -> None:
    frag = json.loads(path.read_text(encoding="utf-8"))
    if extra := set(frag) - {"comparisons", "ablations", "bench"}:
        raise ValueError(f"{path.name}: unknown keys {sorted(extra)}")
    for key, items in frag.items():
        for x in items:
            if not x.get("run_id"):
                raise ValueError(f"{path.name}: an entry of {key} has no run_id")
            if key != "bench" and x.get("stage") not in ("development", "test"):
                raise ValueError(f"{path.name}: an entry of {key} has no valid stage")
            for day in x.get("days", []):
                check_stage(x["stage"], day["symbol"], day["date"])
        results[key] += items


def build(results_dir: Path, studies: list[tuple[str, str, str]]) -> dict[str, dict]:
    """Every output file by its path under site/public/data/."""
    res = {"schema_version": SCHEMA_VERSION, "generated_by": "python/mmml/export_site.py",
           "studies": [], "comparisons": [], "ablations": [], "bench": []}
    files = {}
    for study_id, rel, stage in studies:
        entry, series = export_study(study_id, results_dir / rel, stage)
        res["studies"].append(entry)
        files |= series
    for p in sorted((results_dir / "summary").glob("site_*.json")):
        merge_fragment(res, p)
    return {"results.json": res} | files


def write(files: dict[str, dict], out: Path) -> None:
    for old in (out / "series").glob("*.json"):
        old.unlink()
    for rel, x in files.items():
        p = out / rel
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_text(json.dumps(x, separators=(",", ":"), allow_nan=False) + "\n", encoding="utf-8", newline="\n")


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--results", type=Path, default=REPO / "results")
    ap.add_argument("--out", type=Path, default=REPO / "site" / "public" / "data")
    ap.add_argument("--studies", action="store_true", help="also export the development studies (off: the site shows only results worth reporting)")
    a = ap.parse_args(argv)
    files = build(a.results, STUDIES if a.studies else [])
    write(files, a.out)
    for rel in files:
        print(f"{rel}: {(a.out / rel).stat().st_size / 1024:.0f} KB")
    return 0


if __name__ == "__main__":
    sys.exit(main())
