"""Development-day tuning harness (SPEC 7.1, 8): run mmsim over a config grid x dev days.

    python -m mmml.tune run    --study as1 [--exe PATH] [--resume DIR] [--max-workers 5]
    python -m mmml.tune report DIR          # tables to stdout as markdown
    python -m mmml.tune chart  DIR --out docs/images/dev_tuning_as.png

A study lives in ``results/dev_runs/<stamp>_tune-<study>/``: ``study.json`` (grid, base
config, hashes), a private copy of ``mmsim.exe`` (a rebuild cannot change a running study),
``results.csv`` (one line per cell x day, rewritten atomically) and ``runs/`` (mmsim run
directories). Resuming skips the rows that finished and refuses a changed grid, config,
binary or input file.

Units. Widening, gamma and the requote threshold are specified in basis points so that one
grid means the same thing on both symbols and every price level. They are converted to the
ticks mmsim expects with the mid at the END OF THE WARM-UP of the same day, which is known
before the first scored minute (no lookahead):

    ticks_per_bp            = mid_ticks * 1e-4
    extra_half_spread_ticks = extra_bps * ticks_per_bp
    gamma [1/(tick unit)]   = gamma_bp [1/(bp unit)] / ticks_per_bp

The last line keeps gamma * price dimensionless. The skew per inventory unit is
gamma * sigma^2 * tau, so with sigma in bp/sqrt(s) it is gamma_bp * sigma_bp^2 * tau bp.

Only dev days are accepted, by file name and by .evt header; mmsim has its own guard.
"""

from __future__ import annotations

import argparse
import csv
import ctypes
import hashlib
import itertools
import json
import os
import shutil
import subprocess
import sys
import time
from dataclasses import asdict, dataclass
from pathlib import Path

import numpy as np
import pandas as pd

from mmml.data.evt import read_evt_header
from mmml.ml.rundir import file_hash, git_info, make_run_dir, write_json

REPO = Path(__file__).resolve().parents[2]
DEV_SYMBOLS = ("BTCUSDT", "ETHUSDT")
DEV_DATES = (20241201, 20250101, 20250201, 20250301)
# SPEC 8 asks for a minimum fill count and gives no number. Proposed: 100 maker fills on
# every day used for the choice.
MIN_FILLS_PER_DAY = 100
GB = 1 << 30


class NotADevDay(ValueError):
    pass


def assert_dev_day(symbol: str, date: int) -> None:
    if symbol not in DEV_SYMBOLS or int(date) not in DEV_DATES:
        raise NotADevDay(f"{symbol} {date} is not a dev day (SPEC 7.1); tune.py runs dev days only")


def evt_path(data_dir: Path, symbol: str, date: int) -> Path:
    """Path of a dev-day .evt, checked against its header."""
    assert_dev_day(symbol, date)
    p = Path(data_dir) / f"{symbol}_{date}.evt"
    h = read_evt_header(p)
    assert_dev_day(h.symbol, h.date)
    if (h.symbol, h.date) != (symbol, int(date)):
        raise ValueError(f"{p.name}: header says {h.symbol} {h.date}")
    return p


# --- grid -------------------------------------------------------------------------------

@dataclass(frozen=True, order=True)
class Cell:
    extra_bps: float
    gamma_bp: float
    requote_bps: float = 0.0  # 0 = the 1-tick default
    max_age_ms: int = 5000

    @property
    def id(self) -> str:
        return f"x{self.extra_bps:g}_g{self.gamma_bp:g}_r{self.requote_bps:g}_a{self.max_age_ms}"

    def overrides(self, mid_ticks: float) -> dict[str, float]:
        tpb = mid_ticks * 1e-4
        return {
            "/as/extra_half_spread_ticks": round(self.extra_bps * tpb, 6),
            "/as/gamma": self.gamma_bp / tpb,
            "/as/requote_ticks": max(1.0, round(self.requote_bps * tpb, 6)),
            "/as/max_quote_age_ms": self.max_age_ms,
        }


def study_cells(name: str) -> list[Cell]:
    if name != "as1":
        raise ValueError(f"unknown study {name!r}")
    main = [Cell(x, g) for x, g in itertools.product((0, 0.5, 1, 2, 3, 5, 8), (0.01, 0.1, 1.0))]
    # One-factor checks around the middle gamma: requote threshold, then quote age.
    req = [Cell(x, 0.1, r) for x, r in itertools.product((1, 2, 3, 5), (0.25, 1.0))]
    age = [Cell(x, 0.1, r, 60_000) for x, r in itertools.product((2, 5), (0.25, 1.0))]
    return list(dict.fromkeys(main + req + age))


def check_grid_parity(as_grid: list[dict], ml_grid: list[dict]) -> int:
    """Both arms get the same number of distinct configurations, both can widen, and every
    ML configuration with alpha = beta = 0 is also an AS configuration. Returns the count."""
    def key(c):
        return tuple(sorted(c.items()))

    for nm, g in (("AS", as_grid), ("AS+ML", ml_grid)):
        if len({key(c) for c in g}) != len(g):
            raise ValueError(f"{nm} grid has duplicates")
        if len({c["extra_bps"] for c in g}) < 2:
            raise ValueError(f"{nm} grid cannot widen its quotes")
    if any(c.get("alpha", 0) or c.get("beta", 0) for c in as_grid):
        raise ValueError("AS grid uses the signal")
    if len(as_grid) != len(ml_grid):
        raise ValueError(f"unequal tuning budget: AS {len(as_grid)}, AS+ML {len(ml_grid)}")
    as_keys = {key({k: v for k, v in c.items() if k not in ("alpha", "beta")}) for c in as_grid}
    for c in ml_grid:
        if not c.get("alpha", 0) and not c.get("beta", 0):
            if key({k: v for k, v in c.items() if k not in ("alpha", "beta")}) not in as_keys:
                raise ValueError(f"AS grid lacks the ML configuration {c} at alpha = 0")
    return len(as_grid)


def proposed_prereg_grids() -> tuple[list[dict], list[dict]]:
    """Proposal after study as1, not frozen: 32 configurations per arm. AS spends on a finer
    width grid what AS+ML spends on alpha. Requote (1 tick) and quote age (5 s) are fixed."""
    as_widths = (0.5, 1, 1.25, 1.5, 1.75, 2, 2.25, 2.5, 2.75, 3, 3.5, 4, 4.5, 5, 6, 8)
    gammas = (0.1, 1.0)
    as_grid = [{"extra_bps": float(x), "gamma_bp": g} for x in as_widths for g in gammas]
    ml_grid = [{"extra_bps": float(x), "gamma_bp": g, "alpha": a}
               for x in (1, 2, 3, 5) for g in gammas for a in (0.0, 0.5, 1.0, 2.0)]
    check_grid_parity(as_grid, ml_grid)
    return as_grid, ml_grid


# --- scheduling -------------------------------------------------------------------------

def available_memory() -> int:
    """Physical memory available now, in bytes."""
    if os.name != "nt":
        return os.sysconf("SC_AVPHYS_PAGES") * os.sysconf("SC_PAGE_SIZE")

    class Status(ctypes.Structure):
        _fields_ = [("dwLength", ctypes.c_ulong), ("dwMemoryLoad", ctypes.c_ulong)] + [
            (n, ctypes.c_ulonglong) for n in ("total", "avail", "tpage", "apage", "tvirt", "avirt", "ext")]

    s = Status()
    s.dwLength = ctypes.sizeof(s)
    ctypes.windll.kernel32.GlobalMemoryStatusEx(ctypes.byref(s))
    return s.avail


def job_memory(evt_bytes: int) -> int:
    """mmsim holds the whole day in memory; allow for the simulator state on top."""
    return int(evt_bytes * 1.05) + 300 * (1 << 20)


def pick_next(pending: list[int], running: list[int], budget: int, max_workers: int) -> int | None:
    """Index of the first pending job whose memory fits beside the running ones. A job
    larger than the whole budget still runs, alone."""
    if len(running) >= max_workers:
        return None
    used = sum(running)
    for i, need in enumerate(pending):
        if used + need <= budget or not running:
            return i
    return None


# --- results ----------------------------------------------------------------------------

KEYS = ["cell", "symbol", "date"]
FIELDS = KEYS + [
    "extra_bps", "gamma_bp", "requote_bps", "max_age_ms", "mid_ticks", "status", "run_id", "minutes", "net",
    "fills", "notional", "spread_capture", "adverse_1s", "inventory", "maker_fees", "eod_exit", "half_spread_k_ticks",
    "max_abs_q_frac", "submits", "sharpe_day", "cross_pct", "split_pct", "gap_minutes"]


def row_from_summary(cell: Cell, mid_ticks: float, s: dict) -> dict:
    p, n = s["pnl"], s["sizing"]
    return {
        "cell": cell.id, "symbol": s["symbol"], "date": s["date"], **asdict(cell), "mid_ticks": mid_ticks,
        "status": "ok", "run_id": s["run_id"], "minutes": s["minutes_scored"], "net": p["net"], "fills": s["fills"],
        "notional": p["traded_notional"], "spread_capture": p["spread_capture"],
        "adverse_1s": p["adverse_selection_1s"], "inventory": p["inventory"], "maker_fees": p["maker_fees"],
        "eod_exit": p["eod_exit_cost"], "half_spread_k_ticks": 1.0 / s["calibration"]["k_used"],
        "max_abs_q_frac": s["max_abs_q_lots"] / n["q_max_lots"], "submits": s["orders"]["submits"],
        "sharpe_day": s["minute_series"]["sharpe_annualised_day"],
        "cross_pct": s["fill_sources_pct"]["cross_no_print"], "split_pct": s["fill_sources_pct"]["split_dependent"],
        "gap_minutes": s["gaps"]["scoring_minutes_touched"]}


def load_rows(path: Path) -> dict[tuple, dict]:
    if not path.exists():
        return {}
    with open(path, newline="", encoding="utf-8") as f:
        return {(r["cell"], r["symbol"], int(r["date"])): r for r in csv.DictReader(f)}


def save_rows(path: Path, rows: dict[tuple, dict]) -> None:
    tmp = path.with_suffix(".tmp")
    with open(tmp, "w", newline="", encoding="utf-8") as f:
        w = csv.DictWriter(f, FIELDS)
        w.writeheader()
        for k in sorted(rows):
            w.writerow(rows[k])
    os.replace(tmp, path)


def todo(cells: list[Cell], days: list[tuple[str, int]], rows: dict[tuple, dict]) -> list[tuple[Cell, str, int]]:
    """Cell x day jobs without a finished row (failed rows are retried on resume)."""
    return [(c, s, d) for c in cells for s, d in days
            if rows.get((c.id, s, d), {}).get("status") != "ok"]


# --- running ----------------------------------------------------------------------------

def _sha(path: Path) -> str:
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def _latest_summary(root: Path, name: str, symbol: str, date: int) -> dict:
    found = sorted(root.glob(f"*_{name}_{symbol}_{date}*/summary.json"), key=lambda p: p.stat().st_mtime)
    if not found:
        raise FileNotFoundError(f"no summary.json for {name} {symbol} {date}")
    return json.loads(found[-1].read_text())


def command(exe: Path, cfg: Path, evt: Path, out: Path, name: str, sets: dict, minutes: int = 0) -> list[str]:
    cmd = [str(exe), str(cfg), str(evt), "--out", str(out), "--name", name]
    if minutes:
        cmd += ["--minutes", str(minutes)]
    for k, v in sets.items():
        cmd += ["--set", f"{k}={json.dumps(v)}"]
    return cmd


def reference_mid(exe: Path, cfg: Path, evt: Path, out: Path, symbol: str, date: int) -> float:
    """Mid (ticks) at the end of the warm-up, from a run of the first 31 minutes."""
    subprocess.run(command(exe, cfg, evt, out, "ref", {}, minutes=31), cwd=REPO, check=True, capture_output=True)
    s, h = _latest_summary(out, "ref", symbol, date), read_evt_header(evt)
    if not s["started"]:
        raise RuntimeError(f"{symbol} {date}: the book was not valid at the end of the warm-up")
    z = s["sizing"]
    return z["order_notional_at_start"] / (z["order_size_lots"] * h.lot_size * h.tick_size)


def open_study(study: str, exe: Path, base_cfg: Path, data_dir: Path, resume: Path | None) -> tuple[Path, dict]:
    cells = study_cells(study)
    days = [(s, d) for d in DEV_DATES for s in DEV_SYMBOLS]
    evts = {f"{s}_{d}": evt_path(data_dir, s, d) for s, d in days}
    spec = {"study": study, "cells": [asdict(c) for c in cells], "days": [list(x) for x in days],
            "min_fills_per_day": MIN_FILLS_PER_DAY, "base_config": json.loads(base_cfg.read_text()),
            "inputs": {k: file_hash(p) for k, p in evts.items()}}
    if resume:
        d = Path(resume).resolve()
        old = json.loads((d / "study.json").read_text())
        for k, v in spec.items():
            if old[k] != json.loads(json.dumps(v)):
                raise ValueError(f"cannot resume {d.name}: {k} changed")
        if _sha(d / "mmsim.exe") != old["exe_sha256"]:
            raise ValueError(f"cannot resume {d.name}: the copied mmsim.exe changed")
        return d, old
    d = make_run_dir(REPO / "results" / "dev_runs", f"tune-{study}").resolve()
    shutil.copy2(exe, d / "mmsim.exe")
    write_json(d / "base_config.json", spec["base_config"])
    spec |= {"exe_sha256": _sha(d / "mmsim.exe"), "git": git_info()}
    (d / "runs").mkdir()
    spec["mid_ticks"] = {
        k: reference_mid(d / "mmsim.exe", d / "base_config.json", p, d / "runs", *_split(k)) for k, p in evts.items()}
    write_json(d / "study.json", spec)
    return d, spec


def _split(k: str) -> tuple[str, int]:
    s, d = k.split("_")
    return s, int(d)


def run_study(d: Path, spec: dict, data_dir: Path, max_workers: int, headroom_gb: float) -> int:
    cells = [Cell(**c) for c in spec["cells"]]
    days = [(s, int(x)) for s, x in spec["days"]]
    rows = load_rows(d / "results.csv")
    jobs = todo(cells, days, rows)
    need = {k: job_memory(evt_path(data_dir, *k).stat().st_size) for k in days}
    budget = int(available_memory() - headroom_gb * GB)
    print(f"{d.name}: {len(jobs)} runs to do of {len(cells) * len(days)}, memory budget {budget / GB:.1f} GB, "
          f"max {max_workers} workers", flush=True)
    flags = subprocess.BELOW_NORMAL_PRIORITY_CLASS if os.name == "nt" else 0
    running: list[tuple[subprocess.Popen, tuple, float, int]] = []
    t0, failed = time.time(), 0
    try:
        while jobs or running:
            while jobs:
                i = pick_next([need[(s, x)] for _, s, x in jobs], [r[3] for r in running], budget, max_workers)
                if i is None:
                    break
                c, s, x = jobs[i]
                if running and available_memory() < need[(s, x)] + GB:
                    break  # something else took memory: wait for a run to end
                jobs.pop(i)
                mid = spec["mid_ticks"][f"{s}_{x}"]
                cmd = command(d / "mmsim.exe", d / "base_config.json", evt_path(data_dir, s, x), d / "runs", c.id,
                              c.overrides(mid))
                p = subprocess.Popen(cmd, cwd=REPO, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                                     creationflags=flags)
                running.append((p, (c, s, x), mid, need[(s, x)]))
                time.sleep(1.0)
            time.sleep(0.5)
            for r in [r for r in running if r[0].poll() is not None]:
                running.remove(r)
                p, (c, s, x), mid, _ = r
                if p.returncode == 0:
                    rows[(c.id, s, x)] = row_from_summary(c, mid, _latest_summary(d / "runs", c.id, s, x))
                else:
                    failed += 1
                    rows[(c.id, s, x)] = {"cell": c.id, "symbol": s, "date": x, **asdict(c), "mid_ticks": mid,
                                          "status": f"exit{p.returncode}"}
                save_rows(d / "results.csv", rows)
    finally:
        for r in running:
            r[0].kill()
    print(f"done in {(time.time() - t0) / 60:.1f} min, {failed} failed -> {d / 'results.csv'}", flush=True)
    return 1 if failed else 0


# --- analysis ---------------------------------------------------------------------------

def per_cell(df: pd.DataFrame) -> pd.DataFrame:
    """One line per symbol x cell: sums over the days divided by the number of days, the
    per-day range, and per-notional figures in bp."""
    df = df[df["status"] == "ok"]
    g = df.groupby(["symbol", "cell", "extra_bps", "gamma_bp", "requote_bps", "max_age_ms"], as_index=False)
    out = g.agg(days=("date", "nunique"), net=("net", "mean"), net_min=("net", "min"), net_max=("net", "max"),
                net_sd=("net", "std"), pos_days=("net", lambda x: int((x > 0).sum())), fills=("fills", "mean"),
                min_fills=("fills", "min"), spread_capture=("spread_capture", "mean"), adverse_1s=("adverse_1s", "mean"),
                inventory=("inventory", "mean"), maker_fees=("maker_fees", "mean"), eod_exit=("eod_exit", "mean"),
                notional=("notional", "mean"), minutes=("minutes", "sum"), total=("net", "sum"))
    out["net_per_min"] = out["total"] / out["minutes"]
    for c in ("net", "spread_capture", "adverse_1s", "inventory"):
        out[f"{c}_bp"] = out[c] / out["notional"].where(out["notional"] > 0) * 1e4
    return out


def select(df: pd.DataFrame, min_fills: int = MIN_FILLS_PER_DAY) -> pd.Series | None:
    """SPEC 8 objective on the rows given (one symbol): highest mean net PnL per minute among
    cells with at least ``min_fills`` fills on every day. Ties go to the earlier cell id."""
    if df["symbol"].nunique() != 1:
        raise ValueError("select() takes one symbol")
    t = per_cell(df)
    t = t[(t["min_fills"] >= min_fills) & (t["days"] == df["date"].nunique())]
    if t.empty:
        return None
    return t.sort_values(["net_per_min", "cell"], ascending=[False, True]).iloc[0]


def next_day_check(df: pd.DataFrame, min_fills: int = MIN_FILLS_PER_DAY) -> pd.DataFrame:
    """The walk-forward habit on dev days: choose on d_{i-1}, look at d_i (one symbol)."""
    ds, out = sorted(df["date"].unique()), []
    for a, b in itertools.pairwise(ds):
        s = select(df[df["date"] == a], min_fills)
        if s is None:
            continue
        r = df[(df["date"] == b) & (df["cell"] == s["cell"])].iloc[0]
        out.append({"tuned_on": a, "cell": s["cell"], "net_tuned_on": s["net"], "evaluated_on": b,
                    "net_next": r["net"], "fills_next": r["fills"]})
    return pd.DataFrame(out)


def report(df: pd.DataFrame) -> str:
    t, out = per_cell(df), []
    for sym in DEV_SYMBOLS:
        out += [f"\n### {sym}\n",
                "| Extra (bp) | gamma (1/bp) | Requote (bp) | Age (s) | Net/day | Net by day, min to max | Days > 0 | Fills/day (min) "
                "| Spread capture | Adverse 1 s | Inventory | Maker fees | Net per notional (bp) |",
                "|" + "---:|" * 13]
        u = t[t["symbol"] == sym].sort_values(["max_age_ms", "requote_bps", "gamma_bp", "extra_bps"])
        for r in u.itertuples():
            rq = "1 tick" if r.requote_bps == 0 else f"{r.requote_bps:g}"
            out.append(f"| {r.extra_bps:g} | {r.gamma_bp:g} | {rq} | {r.max_age_ms / 1000:g} | {r.net:,.1f} "
                       f"| {r.net_min:,.0f} to {r.net_max:,.0f} | {r.pos_days}/{r.days} | {r.fills:,.0f} ({r.min_fills:,.0f}) "
                       f"| {r.spread_capture:,.1f} | {r.adverse_1s:,.1f} | {r.inventory:,.1f} | {r.maker_fees:,.1f} | {r.net_bp:+.2f} |")
        one = df[(df["symbol"] == sym) & (df["status"] == "ok")]
        for f in (50, MIN_FILLS_PER_DAY, 200):
            s = select(one, f)
            out.append(f"\nfloor {f}: " + ("none" if s is None else f"{s['cell']} net/day {s['net']:.1f} fills {s['fills']:.0f}"))
        out += ["", next_day_check(one).round(1).to_string(index=False)]
    return "\n".join(out)


def chart(df: pd.DataFrame, out: Path, run_id: str) -> None:
    import matplotlib
    matplotlib.use("Agg")
    import matplotlib.pyplot as plt

    df = df[(df["status"] == "ok") & (df["gamma_bp"] == 0.1) & (df["requote_bps"] == 0) & (df["max_age_ms"] == 5000)]
    ink, grid = "#333333", "#dddddd"
    plt.rcParams.update({"font.size": 9, "axes.edgecolor": grid, "text.color": ink, "axes.labelcolor": ink,
                         "xtick.color": ink, "ytick.color": ink})
    fig, axes = plt.subplots(1, 2, figsize=(9, 3.8), sharey=True)
    for ax, sym in zip(axes, DEV_SYMBOLS):
        u = df[df["symbol"] == sym]
        x = np.array(sorted(u["extra_bps"].unique()))
        m = u.groupby("extra_bps")["net"].mean().reindex(x)
        ax.axhline(0, color=ink, lw=0.8)
        ax.plot(np.arange(len(x)), m, color="#2a5fa5", lw=2, label="Mean of 4 days")
        ax.plot([int(np.searchsorted(x, v)) for v in u["extra_bps"]], u["net"], "o", ms=4.5, mfc="none",
                color="#777777", label="Single day")
        ax.set_xticks(np.arange(len(x)), [f"{v:g}" for v in x])
        ax.set_yscale("symlog", linthresh=100)
        ax.set_yticks([-10000, -1000, -100, 0, 100], ["-10,000", "-1,000", "-100", "0", "100"])
        ax.minorticks_off()
        ax.set_title(sym, loc="left", fontsize=10)
        ax.set_xlabel("Extra half-spread (bp)")
        ax.grid(axis="y", color=grid, lw=0.6)
        ax.set_axisbelow(True)
        for s in ("top", "right"):
            ax.spines[s].set_visible(False)
    axes[0].set_ylabel("Net PnL per day (USDT, symlog)")
    axes[1].legend(frameon=False, loc="lower right")
    fig.suptitle("AS only, development days, base fees: net PnL against quote width", x=0.01, ha="left", fontsize=11)
    fig.text(0.01, 0.005, f"Development days d1-d4, not a test result. gamma = 0.1 per bp, 1-tick requote. {run_id}",
             fontsize=7, color="#666666")
    fig.tight_layout(rect=(0, 0.03, 1, 0.97))
    out.parent.mkdir(parents=True, exist_ok=True)
    fig.savefig(out, dpi=140)


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(prog="mmml.tune")
    sub = ap.add_subparsers(dest="cmd", required=True)
    r = sub.add_parser("run")
    r.add_argument("--study", default="as1")
    r.add_argument("--exe", type=Path, default=REPO / "bin" / "release" / "mmsim.exe")
    r.add_argument("--config", type=Path, default=REPO / "configs" / "as_default.json")
    r.add_argument("--data-dir", type=Path, default=REPO / "data" / "bin")
    r.add_argument("--resume", type=Path)
    r.add_argument("--max-workers", type=int, default=5)
    r.add_argument("--headroom-gb", type=float, default=2.5)
    for name in ("report", "chart"):
        q = sub.add_parser(name)
        q.add_argument("dir", type=Path)
        q.add_argument("--out", type=Path, default=REPO / "docs" / "images" / "dev_tuning_as.png")
    a = ap.parse_args(argv)
    if a.cmd == "run":
        d, spec = open_study(a.study, a.exe, a.config, a.data_dir, a.resume)
        return run_study(d, spec, a.data_dir, a.max_workers, a.headroom_gb)
    df = pd.read_csv(a.dir / "results.csv")
    if a.cmd == "report":
        print(report(df))
    else:
        chart(df, a.out, a.dir.resolve().name)
    return 0


if __name__ == "__main__":
    sys.exit(main())
