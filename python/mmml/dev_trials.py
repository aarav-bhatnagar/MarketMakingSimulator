"""Record of every development trial, for the pre-registration (SPEC 7.1).

    python -m mmml.dev_trials                      # writes results/dev_trials.json
    python -m mmml.dev_trials --check PREREG.json  # is the file's record complete and current?
    ... --extra-root .claude/worktrees/<name>/results/runs   # more run directories; repeatable

Reads ``results/dev_runs/``, the extra roots and ``results/dev_ledger.jsonl``. One entry per run directory (a
study of many mmsim runs is one entry that lists them all), with the days it used, its
results and its failures. The purpose of each trial and the use of each dev day are written by hand in
``configs/dev_trial_notes.json``; a run without a purpose is an error, so nothing is left out
silently. ``required`` names runs that lie outside ``results/dev_runs``: the script fails if
no root holds them. ``not_kept`` holds entries for runs without a permanent run directory.
Runs of the generated market (``SYNTHETIC``) are not trials.
"""

from __future__ import annotations

import argparse
import csv
import json
import re
import sys
from fnmatch import fnmatchcase
from pathlib import Path

from mmml.ml.rundir import DEFAULT_DEV_LEDGER, REPO_ROOT, write_json
from mmml.ml.splits import DEV_DATES
from mmml.prereg import check_dev_record

DEV_RUNS = REPO_ROOT / "results" / "dev_runs"
NOTES = REPO_ROOT / "configs" / "dev_trial_notes.json"
_RUN = re.compile(r"^\d{8}T\d{6}Z_")
_SYMBOL_DAY = re.compile(r"([A-Z0-9]{5,16})_(\d{8})(?:_\d+)?$")


def _json(p: Path) -> dict:
    return json.loads(p.read_text(encoding="utf-8"))


def _outcome(run: Path) -> dict:
    """Net PnL and fills of one mmsim run, over its scored minutes."""
    s = _json(run / "summary.json")
    return {"arm": s.get("arm"), "minutes": round(s.get("minutes_scored", 0), 1),
            "net": round(s["pnl"]["net"], 2) if "pnl" in s else None, "fills": s.get("fills")}


def _mmsim_runs(d: Path) -> tuple[list[str], set[tuple[str, int]], list[str], dict]:
    """Run IDs, symbol-days, failures and results of the mmsim run directories in ``d``."""
    ids, used, bad, results = [], set(), [], {}
    for r in sorted(p for p in d.iterdir() if p.is_dir() and _RUN.match(p.name)) if d.is_dir() else []:
        ids.append(r.name)
        if m := _SYMBOL_DAY.search(r.name):
            used.add((m.group(1), int(m.group(2))))
        if not (r / "summary.json").exists():
            bad.append(f"{r.name}: not finished (no summary.json)")
            continue
        results[r.name] = _outcome(r)
        if (c := _json(r / "summary.json").get("checks")) and not all(v for v in c.values() if isinstance(v, bool)):
            bad.append(f"{r.name}: a check failed")
    return ids, used, bad, results


def describe(d: Path, ledger: list[dict]) -> dict:
    """Entry of one directory of ``results/dev_runs`` (without its purpose)."""
    ids, used, bad, results = [], set(), [], {}
    cfg = _json(d / "config.json") if (d / "config.json").exists() else {}
    lines = [e for e in ledger if e["run_id"] == d.name]
    if "horizon_us" in cfg and "symbols" in cfg:  # walkforward: every feature file it read counts
        kind, ids = "signal", [d.name]
        if (d / "inputs.json").exists():
            used = {(m.group(1), int(m.group(2))) for k in _json(d / "inputs.json") if (m := _SYMBOL_DAY.search(Path(k).stem))}
        if not (d / "metrics.json").exists():
            bad.append("not finished (no metrics.json)")
        elif not lines:
            bad.append("no line in the dev ledger")
        for f in sorted((d / "folds").glob("*.json")):
            results[f.stem] = {"ic": _json(f)["test_metrics"]["ic"]}
    elif (d / "pnl_1min.csv").exists() or (d / "summary.json").exists() or _SYMBOL_DAY.search(d.name) and "as" in cfg:
        kind, ids = "backtest", [d.name]
        m = _SYMBOL_DAY.search(d.name)
        used = {(m.group(1), int(m.group(2)))} if m else set()
        if not (d / "summary.json").exists():
            bad.append("not finished (no summary.json)")
        else:
            results[d.name] = _outcome(d)
    elif "symbol" in cfg and "date" in cfg:
        kind, ids, used = "check", [d.name], {(cfg["symbol"], int(cfg["date"]))}
        if not (d / "metrics.json").exists():
            bad.append("not finished (no metrics.json)")
        else:
            results = {k: {"ic": v["ic"]} for k, v in _json(d / "metrics.json").get("ic_sample", {}).items()}
    else:
        kind = "study"
        for sub in ("runs", "smoke"):
            i, u, b, o = _mmsim_runs(d / sub)
            ids, used, bad, results = ids + i, used | u, bad + b, results | o
        if (d / "results.csv").exists():
            with open(d / "results.csv", newline="", encoding="utf-8") as f:
                bad += [f"{r['cell']} {r['symbol']} {r['date']}: {r['status']}" for r in csv.DictReader(f)
                        if r.get("status", "ok") != "ok"]
        else:
            bad.append("no results.csv")
        for log in ("log.txt", "err.txt"):
            if (d / log).exists():
                text = (d / log).read_text(encoding="utf-8", errors="replace")
                bad += [f"{log}: {x.strip()[:200]}" for x in text.splitlines() if re.search(r"FAILED|Error\b", x)]
    return {"run_id": d.name, "kind": kind, "symbols": sorted({s for s, _ in used}),
            "days": sorted({x for _, x in used}), "n_runs": len(ids), "runs": ids if ids != [d.name] else [],
            "results": results, "failures": bad}


def collect(dev_runs: Path = DEV_RUNS, ledger_path: Path = DEFAULT_DEV_LEDGER, notes_path: Path = NOTES,
            extra_roots: tuple[Path, ...] | list[Path] = ()) -> dict:
    """{"dev_days": ..., "dev_trials": ...}, as the prereg holds them."""
    notes = _json(Path(notes_path))
    ledger = []
    if Path(ledger_path).exists():
        ledger = [json.loads(x) for x in Path(ledger_path).read_text(encoding="utf-8").splitlines() if x.strip()]
    found: dict[str, Path] = {}
    for root in (dev_runs, *extra_roots):  # a run copied to a second root is the same run
        for d in Path(root).iterdir():
            if d.is_dir() and _RUN.match(d.name) and "_SYNTHETIC_" not in d.name:
                found.setdefault(d.name, d)
    trials = [describe(d, ledger) for d in found.values()]
    known = set(found)
    if absent := sorted(set(notes.get("required", [])) - known):
        raise ValueError(f"required runs not found, pass their directory with --extra-root: {', '.join(absent)}")
    for rid in sorted({e["run_id"] for e in ledger} - known):  # logged, but its directory is gone
        mine = [e for e in ledger if e["run_id"] == rid]
        trials.append({"run_id": rid, "kind": "signal", "symbols": sorted({e["symbol"] for e in mine}),
                       "days": sorted({e["day"] for e in mine}), "n_runs": 1, "runs": [], "results": {},
                       "failures": ["in the dev ledger, but the run directory is missing"]})
    for t in notes.get("not_kept", []):
        if t["run_id"] in known:
            raise ValueError(f"{t['run_id']} is listed as not kept, but its directory exists")
        trials.append({"kind": "backtest", "n_runs": 1, "runs": [], "results": {}, "failures": [], **t})
    missing = []
    for t in trials:
        if "purpose" not in t:  # first matching pattern of the name after the time stamp
            name = _RUN.sub("", t["run_id"])
            t["purpose"] = next((v for k, v in notes["purposes"].items() if fnmatchcase(name, k)), None)
        if not t["purpose"]:
            missing.append(t["run_id"])
    if missing:
        raise ValueError(f"{notes_path}: no purpose for {', '.join(missing)}")
    trials.sort(key=lambda t: t["run_id"])
    out = {"dev_days": notes["dev_days"], "dev_trials": trials}
    check_dev_record(**out)
    return out


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(prog="python -m mmml.dev_trials", description=__doc__.split("\n")[0])
    ap.add_argument("--dev-runs", type=Path, default=DEV_RUNS)
    ap.add_argument("--extra-root", type=Path, action="append", default=[],
                    help="another directory of run directories, e.g. of an agent worktree; repeatable")
    ap.add_argument("--ledger", type=Path, default=DEFAULT_DEV_LEDGER)
    ap.add_argument("--notes", type=Path, default=NOTES)
    ap.add_argument("--out", type=Path, default=REPO_ROOT / "results" / "dev_trials.json")
    ap.add_argument("--check", type=Path, metavar="PREREG", help="compare with a pre-registration; writes nothing")
    a = ap.parse_args(argv)
    rec = collect(a.dev_runs, a.ledger, a.notes, a.extra_root)
    t = rec["dev_trials"]
    if a.check:
        pre = _json(a.check)
        bad = [k for k in rec if pre.get(k) != rec[k]]
        print(f"{a.check}: " + (f"differs in {', '.join(bad)}" if bad else "complete"))
        return 1 if bad else 0
    write_json(a.out, rec)
    print(f"{len(t)} trials, {sum(x['n_runs'] for x in t)} runs, {sum(len(x['failures']) for x in t)} failures -> {a.out}")
    for d in DEV_DATES:
        print(f"  {d}: used by {sum(d in x['days'] for x in t)} trials")
    for x in t:
        for f in x["failures"]:
            print(f"  {x['run_id']}: {f}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
