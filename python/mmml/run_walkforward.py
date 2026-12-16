"""The final walk-forward evaluation (SPEC 7, 7.1, 8): one command, safe to run again.

    $env:PYTHONPATH="python"
    .venv\\Scripts\\python -m mmml.run_walkforward --dry-run     # plan, run count, time
    .venv\\Scripts\\python -m mmml.run_walkforward               # start, or continue after a stop

First ``walkforward`` trains the registered models, the primary first, and writes the .sig files of
every fold (train on d_1..d_{i-2}, stop early on d_{i-1}, predict d_{i-1} and d_i). It keeps back all
test-day metrics. Then the folds run in date order, symbols in turn. For each fold and variant (the
primary, then every ablation of the pre-registration):

1. run the validation grid of AS and of AS+ML (equal counts) on d_{i-1};
2. write the frozen selection file;
3. run the test day d_i once: AS, AS+ML and, for the primary, flat and fill-matched AS.

A whole fold, ablations included, is finished before the next fold tunes on its test day. At the end
``walkforward --score`` adds the prediction metrics.

Choice of the setting (``choose``), the same function for both arms. SPEC 8: the highest mean
net PnL per scored minute among the settings with at least ``min_fills_per_day`` fills. SPEC
does not say what happens when no setting reaches the floor. Proposed, and used here: take the
setting with the most fills (then the higher net PnL, then the earlier grid point). It is always
a grid point, as the guard requires, it keeps every test day in the sample, and it does not
reward an arm for not trading. The fold is flagged (``floor_met`` = false) and the report counts it.

State is what is on disk: a validation run counts when its summary is complete, a test run only
when mmsim also wrote its ``result`` line to the test ledger. A finished run is never repeated.
A validation run that was cut off is repeated, with a reason that the driver writes. A test day
that was cut off (a ledger line without a result) is NOT repeated: the driver stops until somebody
passes ``--rerun-reason TEXT``, which goes into the ledger. On any refusal or failure nothing new
starts, runs in progress are left to finish, and the exit code is 3. Ctrl-C does the same.

An ablation whose ``config`` patch changes nothing has the primary's AS arm as its baseline, so
those AS runs are reused, not repeated. ``check_variants`` holds the conditions for this.
"""

from __future__ import annotations

import argparse
import copy
import ctypes
import hashlib
import json
import os
import shutil
import subprocess
import sys
import time
from dataclasses import dataclass, field
from datetime import datetime, timezone
from pathlib import Path

from mmml import wf_adapter as wf
from mmml.data.evt import read_evt_header
from mmml.ml.featio import discover_dates, feature_path
from mmml.ml.rundir import file_hash, make_run_dir, write_json
from mmml.ml.splits import DEV_DATES, DEV_SYMBOLS, Fold, is_dev_day, walk_forward_folds
from mmml.tune import GB, available_memory, job_memory, pick_next, proposed_prereg_grids

REPO = Path(__file__).resolve().parents[2]
# For the time estimate. The full-day runs of 20261215T133048Z_tune-as1 took 24.5 s per GB of
# .evt inside the day loop, several at a time; the rest allows for loading.
SECONDS_PER_GB = 27
FILL_MATCH_SIMS = 8  # assumed steps of one fill_matched search (at most max_iter + 1)
SECONDS_PER_TRAIN_DAY = 10


class Stop(RuntimeError):
    """The evaluation cannot go on without somebody looking at it."""


# --- variants ---------------------------------------------------------------------------

MAX_EXTRA_BPS = 100.0


def merge_patch(target, patch):
    """RFC 7386, as nlohmann::json::merge_patch."""
    if not isinstance(patch, dict):
        return copy.deepcopy(patch)
    out = copy.deepcopy(target) if isinstance(target, dict) else {}
    for k, v in patch.items():
        if v is None:
            out.pop(k, None)
        else:
            out[k] = merge_patch(out.get(k), v)
    return out


@dataclass(frozen=True)
class Variant:
    name: str  # "primary" or the name of an ablation
    selection: str
    config: dict
    grids: dict
    model: str  # exp_id of its model
    shares_as: bool  # its AS arm is the primary's

    @property
    def tunes(self) -> bool:
        return self.name == "primary" or self.selection != "primary"


def complete(cfg: dict, grids: dict) -> dict:
    """primary_config with the one field it may leave out, the default limit of the bp width search
    (kDefaultMaxExtraBps in day_guard.hpp)."""
    fm = cfg.get("fill_matched", {})
    if "extra_half_spread_bps" not in grids["as"][0] or "max_extra_bps" in fm or "max_extra_ticks" in fm:
        return cfg
    return merge_patch(cfg, {"fill_matched": {"max_extra_bps": MAX_EXTRA_BPS}})


def variants(pre: wf.Prereg) -> list[Variant]:
    grids, models = pre.raw["grids"], pre.models()
    base = complete(pre.raw["primary_config"], grids)
    out = [Variant("primary", "primary", base, grids, models["primary"].exp_id, False)]
    for name, ab in pre.ablations.items():
        cfg = merge_patch(base, ab.get("config", {}))
        out.append(Variant(name, ab.get("selection", "primary"), cfg, ab.get("grids", grids), models[name].exp_id, cfg == base))
    return out


def check_variants(vs: list[Variant]) -> list[str]:
    """Ablations that the guard or the one-use rule would stop half way through. ``load_prereg``
    has already refused a selection that is shared by different models."""
    out, p, names = [], vs[0], [v.selection for v in vs[1:] if v.tunes]
    for v in vs[1:]:
        at = f"ablation {v.name}: "
        if not v.tunes:
            if v.shares_as:
                out.append(at + "it has the config and the selection of the primary, so it would repeat its test runs")
            continue
        if names.count(v.selection) > 1:
            out.append(at + f"selection {v.selection} is used twice")
        if v.shares_as and v.grids["as"] != p.grids["as"]:
            out.append(at + "its baseline is the primary AS arm, so it must list the same AS grid")
        if v.shares_as and v.model == p.model and any(g in p.grids["as_ml"] for g in v.grids["as_ml"]):
            out.append(at + "it has the model and config of the primary, so the AS+ML grids may not share a point")
    for i, a in enumerate(vs[1:]):
        for b in vs[i + 2:]:
            if (a.config, a.model) != (b.config, b.model):
                continue
            if not (a.tunes and b.tunes) or not a.shares_as or any(g in b.grids["as_ml"] for g in a.grids["as_ml"]):
                out.append(f"ablations {a.name} and {b.name} would run the same settings twice")
    return out


def choose(rows: list[dict], floor: int) -> tuple[int, bool]:
    """Index of the chosen setting and whether the fill floor was met. ``rows`` follow the grid
    and have ``net``, ``minutes`` and ``fills``. See the module text."""
    def rate(i):
        return rows[i]["net"] / rows[i]["minutes"]
    idx = range(len(rows))
    if ok := [i for i in idx if rows[i]["fills"] >= floor]:
        return max(ok, key=lambda i: (rate(i), -i)), True
    return max(idx, key=lambda i: (rows[i]["fills"], rate(i), -i)), False


# --- one mmsim run ----------------------------------------------------------------------

@dataclass
class Job:
    key: str  # directory below sims/
    stage: str  # dev | validation | test
    symbol: str
    day: int
    ablation: str
    strategy: str
    arm: str
    config: dict
    sig: Path | None = None
    selection: Path | None = None


@dataclass(frozen=True)
class Done:
    dir: Path
    summary: dict


def sha256(path: Path) -> str:
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def _busy(log: Path) -> bool:
    """A process started earlier still has this log open (Windows then refuses to rename it)."""
    if os.name != "nt" or not log.exists():
        return False
    tmp = log.with_name(log.name + ".x")
    try:
        os.rename(log, tmp)
    except OSError:
        return True
    os.rename(tmp, log)
    return False


def _tail(path: Path, n: int = 400) -> str:
    return path.read_text(encoding="utf-8", errors="replace").strip()[-n:] if path.exists() else ""


def _diff(a, b, at: str = "") -> str:
    """Where two configs first differ; empty if they are equal."""
    if isinstance(a, dict) and isinstance(b, dict):
        for k in sorted(set(a) | set(b)):
            if k not in a or k not in b:
                return f"{at}/{k}"
            if d := _diff(a[k], b[k], f"{at}/{k}"):
                return d
        return ""
    return "" if a == b else at


# --- the evaluation ---------------------------------------------------------------------

@dataclass
class Options:
    root: Path = REPO
    prereg: Path | None = None
    data_dir: Path | None = None
    feature_dir: Path | None = None
    exe: Path | None = None
    max_workers: int = 5
    headroom_gb: float = 1.5
    memory_wait_min: float = 60
    rerun_reason: str | None = None
    new_run: bool = False

    def __post_init__(self):
        self.root = Path(self.root).resolve()
        self.prereg = Path(self.prereg or self.root / "configs" / "prereg.json").resolve()
        self.data_dir = Path(self.data_dir or self.root / "data" / "bin").resolve()
        self.feature_dir = Path(self.feature_dir or self.root / "data" / "features").resolve()
        self.exe = Path(self.exe or self.root / "bin" / "release" / "mmsim.exe").resolve()
        self.ledger = self.root / "results" / "test_ledger.jsonl"
        self.runs = self.root / "results" / "runs"


@dataclass
class Evaluation:
    opt: Options
    pre: wf.Prereg
    dir: Path | None = None  # None: planning only
    records: list[dict] = field(default_factory=list)

    def __post_init__(self):
        self.variants, self.models = variants(self.pre), list({m.exp_id: m for m in self.pre.models().values()}.values())
        self.floor = self.pre.min_fills
        days = self.pre.test_days
        self.folds: list[tuple[str, Fold]] = sorted(
            ((s, f) for s in days for f in walk_forward_folds([*DEV_DATES, *days[s]])),
            key=lambda x: (x[1].test_date, x[0]))
        self._hashes: dict[Path, str] = {}
        self.interrupted = False

    def log(self, text: str) -> None:
        line = f"{datetime.now(timezone.utc):%Y-%m-%dT%H:%M:%SZ} {text}"
        print(line, flush=True)
        if self.dir:
            with open(self.dir / "events.log", "a", encoding="utf-8") as f:
                f.write(line + "\n")

    def evt(self, symbol: str, day: int) -> Path:
        return self.opt.data_dir / f"{symbol}_{day}.evt"

    def _sha(self, p: Path) -> str:
        if p not in self._hashes:
            self._hashes[p] = sha256(p)
        return self._hashes[p]

    # --- before anything runs
    def days_used(self) -> list[tuple[str, int]]:
        return sorted({(s, d) for s, f in self.folds for d in (*f.train_dates, f.val_date, f.test_date)})

    def problems(self) -> list[str]:
        o, out = self.opt, check_variants(self.variants)
        for s, ds in self.pre.test_days.items():
            if s not in DEV_SYMBOLS:
                out.append(f"{s} has no development days")
            if extra := set(discover_dates(o.feature_dir, s)) - {*DEV_DATES, *ds}:
                out.append(f"{o.feature_dir} has days of {s} that are not registered: {sorted(extra)}")
        for s, d in self.days_used():
            p = feature_path(o.feature_dir, s, d)
            if not p.exists() or not p.with_suffix(".json").exists():
                out.append(f"no features {p}")
            if d < max(DEV_DATES):
                continue  # only trained on
            if not self.evt(s, d).exists():
                out.append(f"no events {self.evt(s, d)}")
                continue
            h = read_evt_header(self.evt(s, d))
            if (h.symbol, h.date) != (s, d):
                out.append(f"{self.evt(s, d).name}: the header says {h.symbol} {h.date}")
        raw = self.pre.raw
        for key, at in (("model_latency_us", "exec"), ("order_notional", "as"), ("q_max_units", "as")):
            if raw.get(key) is None or raw["primary_config"].get(at, {}).get(key) != raw[key]:
                out.append(f"prereg: {key} differs from primary_config/{at}/{key}")
        if not o.exe.exists():
            out.append(f"no {o.exe}")
        else:
            src = [p for d in ("include", "src", "apps") for p in (o.root / "cpp" / d).rglob("*.?pp")]
            if any(p.stat().st_mtime > o.exe.stat().st_mtime for p in src):
                out.append(f"{o.exe.name} is older than the C++ sources: run .\\build.bat release")
        if not (o.root / ".git").is_dir():
            out.append(f"{o.root} is not a main checkout (mmsim refuses linked worktrees)")
        elif not wf.git_state(o.root)[1]:
            out.append("the git tree is not clean")
        for m in self.models:
            try:
                m.command([], o.feature_dir, o.runs, o.ledger, o.prereg, None)
            except ValueError as e:
                out.append(str(e))
        if any(e["prereg_sha256"] != self.pre.sha256 for e in wf.ledger_lines(o.ledger)):
            out.append(f"{o.ledger} has lines of another pre-registration")
        return out

    def plan(self) -> dict:
        """Counts and a rough time, from file sizes only."""
        o, n, seconds, rows, biggest = self.opt, {"train": 0, "validation": 0, "test": 0}, 0.0, [], 0
        budget = available_memory() - o.headroom_gb * GB
        specs = len(self.models)
        for s, f in self.folds:
            size = {d: self.evt(s, d).stat().st_size if self.evt(s, d).exists() else 0 for d in (f.val_date, f.test_date)}
            biggest = max(biggest, *(job_memory(b) for b in size.values()))

            def spend(day: int, runs: int, sims: int = 0) -> float:
                workers = max(1, min(o.max_workers, runs, int(budget // job_memory(size[day]))))
                return (sims or runs) * size[day] / GB * SECONDS_PER_GB / workers
            val, test, t = 0, 1, specs * SECONDS_PER_TRAIN_DAY * len(f.train_dates) + spend(f.test_date, 1, FILL_MATCH_SIMS)
            for v in self.variants:
                arms = 1 if v.shares_as else 2
                if v.tunes:
                    val, t = val + arms * len(v.grids["as"]), t + spend(f.val_date, arms * len(v.grids["as"]))
                k = 3 if v.name == "primary" else arms
                test, t = test + k, t + spend(f.test_date, k)
            for key, k in (("train", specs), ("validation", val), ("test", test)):
                n[key] += k
            seconds += t
            rows.append({"symbol": s, "train": list(f.train_dates), "val": f.val_date, "test": f.test_date,
                         "validation_runs": val, "test_runs": test, "hours": t / 3600})
        return {"folds": rows, "runs": n, "hours": seconds / 3600, "largest_run_gb": biggest / GB,
                "memory_for_runs_gb": budget / GB}

    # --- state on disk
    def _ledger(self, job: Job) -> tuple[list[dict], list[dict]]:
        """The ledger's (use, result) lines for a test run."""
        want = (job.symbol, job.day, job.ablation, job.strategy, job.arm)
        mine = [e for e in wf.ledger_lines(self.opt.ledger)
                if (e["symbol"], e["day"], e.get("ablation"), e.get("strategy"), e.get("arm")) == want]
        return [e for e in mine if e["stage"] == "simulate"], [e for e in mine if e["stage"] == "result"]

    def finished(self, job: Job) -> Done | None:
        found = []
        for p in (self.dir / "sims" / job.key).glob("*/summary.json"):
            try:
                found.append(Done(p.parent, json.loads(p.read_text())))
            except json.JSONDecodeError:
                continue  # cut off while it was written
        if job.stage == "test":
            ok = [e["run_id"] for e in self._ledger(job)[1] if e["checks_ok"] is True]
            found = [d for d in found if d.dir.name in ok]
        if not found:
            return None
        done = max(found, key=lambda d: d.summary["run_id"])
        c = done.summary["checks"]
        if not (c["ledger_ok"] and c["engine_ok"] and c["qmax_ok"] and c["decomposition_ok"] and c["final_position_lots"] == 0):
            raise Stop(f"{job.key}: the run failed its own checks, see {done.dir}")
        if at := _diff(job.config, json.loads((done.dir / "config.json").read_text())):
            raise Stop(f"{job.key}: the config that ran differs at {at}; primary_config must be complete and unchanged")
        meta = json.loads((done.dir / "meta.json").read_text())
        for what, path, got in (("signal", job.sig, meta["inputs"].get("sig")),
                                ("selection", job.selection, meta.get("selection"))):
            if path and (got or {}).get("sha256") != self._sha(path):
                raise Stop(f"{job.key}: the {what} file changed after the run")
        return done

    def _reason(self, job: Job) -> str | None:
        """The rerun reason to pass, if any. Stops when a test day would be used again."""
        if job.stage == "test":
            uses, results = self._ledger(job)
            if not uses:
                return None
            if not self.opt.rerun_reason:
                what = ("started but did not finish" if not results else "failed its checks" if not results[-1]["checks_ok"]
                        else "was run by another evaluation")
                raise Stop(f"{job.symbol} {job.day} {job.ablation}/{job.strategy}/{job.arm} {what} (run {uses[-1]['run_id']}). "
                           f"A test day is used once: find out why, then pass --rerun-reason TEXT")
            return self.opt.rerun_reason
        if job.stage == "validation":
            want = ("validation", job.symbol, job.day, job.ablation, job.strategy)
            for e in wf.ledger_lines(self.opt.ledger):
                if (e["stage"], e["symbol"], e["day"], e.get("ablation"), e.get("strategy")) == want \
                        and not _diff(e["config"]["as"], job.config["as"]):
                    return f"run_walkforward: tuning run {e['run_id']} was cut off or belongs to another evaluation"
        return None

    # --- running
    def command(self, job: Job, reason: str | None) -> list[str]:
        out = self.dir / "sims" / job.key
        write_json(out / "config.json", job.config)
        cmd = [str(self.dir / "mmsim.exe"), str(out / "config.json"), str(self.evt(job.symbol, job.day)), "--out", str(out)]
        if job.sig:
            cmd += ["--sig", str(job.sig)]
        if job.stage != "dev":
            cmd += ["--prereg", str(self.pre.path), "--ablation", job.ablation]
            cmd += ["--stage", "validation"] if job.stage == "validation" else ["--selection", str(job.selection)]
        return cmd + (["--rerun-reason", reason] if reason else [])

    def start(self, cmd: list[str], log: Path) -> subprocess.Popen:
        # A new process group, so that Ctrl-C reaches the driver but never a run on a test day.
        flags = subprocess.BELOW_NORMAL_PRIORITY_CLASS | subprocess.CREATE_NEW_PROCESS_GROUP if os.name == "nt" else 0
        with open(log, "ab") as f:
            return subprocess.Popen(cmd, cwd=self.opt.root, stdin=subprocess.DEVNULL, stdout=f, stderr=f,
                                    env=wf.child_env(self.opt.root), creationflags=flags)

    def _wait_memory(self, need: int, what: str) -> None:
        t0, told = time.monotonic(), False
        while available_memory() < need + self.opt.headroom_gb * GB:
            if time.monotonic() - t0 > self.opt.memory_wait_min * 60:
                raise Stop(f"{what} needs {need / GB:.1f} GB and {self.opt.headroom_gb:g} GB to spare; "
                           f"only {available_memory() / GB:.1f} GB are free")
            if not told:
                self.log(f"waiting for memory: {what} needs {need / GB:.1f} GB")
                told = True
            time.sleep(5)

    def _wait_orphan(self, log: Path) -> None:
        """Wait for a run that an earlier, killed driver left behind."""
        if _busy(log):
            self.log(f"waiting for a run that is still going: {log.parent.name}")
            while _busy(log):
                time.sleep(1)

    def run_jobs(self, jobs: list[Job]) -> list[Done]:
        """Runs what is not finished yet, as many at a time as fit in memory."""
        todo = []
        for j in jobs:
            self._wait_orphan(self.dir / "sims" / j.key / "log.txt")
            if not self.finished(j):
                todo.append((j, self._reason(j)))
        need = {(j.symbol, j.day): job_memory(self.evt(j.symbol, j.day).stat().st_size) for j, _ in todo}
        running: list[tuple[subprocess.Popen, Job]] = []
        error, budget = None, 0
        while running or (todo and not error):
            try:
                while todo and not error:
                    if not running:
                        j = todo[0][0]
                        self._wait_memory(need[(j.symbol, j.day)], f"{j.symbol} {j.day}")
                        budget = int(available_memory() - self.opt.headroom_gb * GB)
                    i = pick_next([need[(j.symbol, j.day)] for j, _ in todo], [need[(j.symbol, j.day)] for _, j in running],
                                  budget, self.opt.max_workers)
                    if i is None:
                        break
                    j, reason = todo[i]
                    if running and available_memory() < need[(j.symbol, j.day)] + self.opt.headroom_gb * GB:
                        break  # something else took memory: wait for a run to end
                    todo.pop(i)
                    running.append((self.start(self.command(j, reason), self.dir / "sims" / j.key / "log.txt"), j))
                time.sleep(0.1)
                for r in [r for r in running if r[0].poll() is not None]:
                    running.remove(r)
                    p, j = r
                    allowed = (0, 4) if j.arm == "fill_matched" else (0,)  # 4: no match, flagged in the summary
                    if p.returncode not in allowed or not self.finished(j):
                        error = error or (f"{j.key} ended with exit code {p.returncode}: "
                                          f"{_tail(self.dir / 'sims' / j.key / 'log.txt')}")
            except KeyboardInterrupt:
                if self.interrupted:
                    raise
                self.interrupted, error = True, error or "interrupted by the user"
                self.log(f"interrupted: {len(running)} runs in progress are left to finish")
            except (Stop, OSError, ValueError) as e:
                error = error or str(e)
        if error:
            raise Stop(error)
        return [self.finished(j) for j in jobs]

    def _child(self, cmd: list[str], log: Path, what: str) -> None:
        """Runs a step of walkforward to its end, also after Ctrl-C: it may be using test days."""
        p = self.start(cmd, log)
        while p.poll() is None:
            try:
                time.sleep(0.1)
            except KeyboardInterrupt:
                self.interrupted = True
                self.log(f"interrupted: {what} is left to finish")
        if p.returncode:
            raise Stop(f"{what} ended with exit code {p.returncode}: {_tail(log)}")
        if self.interrupted:
            raise Stop("interrupted by the user")

    def signals(self, m: wf.Model) -> tuple[Path, dict[tuple[str, int], wf.Signal]]:
        """The signal run of a model: every fold of every symbol."""
        work, folds = self.dir / "signals" / m.exp_id, [(s, f.test_date) for s, f in self.folds]
        log, what = work / "log.txt", f"training the {m.variant} model"
        self._wait_orphan(log)
        if not wf.find_run(work, folds):
            used = [e for e in wf.ledger_lines(self.opt.ledger) if (e["exp_id"], e["stage"]) == (m.exp_id, "signal")]
            if used and not self.opt.rerun_reason:
                raise Stop(f"the predictions of the {m.variant} model were started (run {used[-1]['run_id']}) but are not complete "
                           f"in {work}. A test day is used once: find out why, then pass --rerun-reason TEXT")
            if not wf.git_state(self.opt.root)[1]:
                raise Stop("the git tree is not clean")
            size = [sum(feature_path(self.opt.feature_dir, s, d).stat().st_size for x, d in self.days_used() if x == s)
                    for s in self.pre.test_days]
            self._wait_memory(2 * (sum(size) if m.spec["pool"] else max(size)), what)
            work.mkdir(parents=True, exist_ok=True)
            self.log(what)
            self._child(m.command(list(self.pre.test_days), self.opt.feature_dir, work, self.opt.ledger, self.pre.path,
                                  self.opt.rerun_reason if used else None), log, what)
        run = wf.find_run(work, folds)
        if not run:
            raise Stop(f"{what} did not write every fold: {_tail(log)}")
        if cmd := wf.wrap_command(run, self.pre.raw["model_latency_us"]):
            self._child(cmd, work / "wrap.txt", f"wrapping the signals of the {m.variant} model")
        return run, wf.signals(run, m)

    # --- one fold
    def job(self, v: Variant, strategy: str, stage: str, symbol: str, f: Fold, tuned: dict, sig: wf.Signal, label: str,
            arm: str = "as", selection: Path | None = None, target: int = 0) -> Job:
        cfg = copy.deepcopy(v.config)
        cfg["as"].update(tuned)
        cfg.setdefault("fill_matched", {})["target_fills"] = target
        cfg |= {"name": f"{label}-{v.name}", "arm": arm}
        ml = sig.test_sig if stage == "test" else sig.val_sig
        return Job(f"{symbol}_{f.test_date}/{v.name}/{label}", stage, symbol, f.test_date if stage == "test" else f.val_date,
                   v.name, strategy, arm, cfg, ml if strategy == "as_ml" else None, selection)

    def tune(self, v: Variant, symbol: str, f: Fold, sig: wf.Signal, primary_as: list[dict] | None) -> dict:
        """The validation grids of both arms on d_{i-1}, then the frozen selection file."""
        stage = "dev" if is_dev_day(symbol, f.val_date) else "validation"
        arms = ["as_ml"] if v.shares_as else ["as", "as_ml"]
        jobs = [self.job(v, a, stage, symbol, f, g, sig, f"v-{a}-{i:02d}") for a in arms for i, g in enumerate(v.grids[a])]
        done = iter(self.run_jobs(jobs))
        rows = {"as": primary_as} if v.shares_as else {}
        for a in arms:
            rows[a] = [{"point": g, "net": r.summary["pnl"]["net"], "minutes": r.summary["minutes_scored"],
                        "fills": r.summary["fills"], "run": r.dir.relative_to(self.dir).as_posix()}
                       for g, r in zip(v.grids[a], done)]
        picks = {a: choose(rows[a], self.floor) for a in ("as", "as_ml")}
        chosen = {a: {"setting": v.grids[a][i], "floor_met": ok, "val_fills": rows[a][i]["fills"], "val_net": rows[a][i]["net"]}
                  for a, (i, ok) in picks.items()}
        sel = {"schema": "mmsim-selection-1", "frozen": True, "selection": v.selection, "symbol": symbol,
               "test_day": f.test_date, "val_day": f.val_date, "prereg_sha256": self.pre.sha256,
               "strategies": {a: c["setting"] for a, c in chosen.items()},
               "signal": {"horizon_us": sig.horizon_us, "model_id": sig.model_id, "model_sha256": sig.model_sha256}}
        path = self.dir / "selections" / f"{symbol}_{f.test_date}_{v.selection}.json"
        if not path.exists():
            write_json(path.with_suffix(".tuning.json"), {"min_fills_per_day": self.floor, "chosen": chosen, "rows": rows})
            write_json(path, sel)
            self.log(f"{symbol} {f.test_date} {v.name}: " + ", ".join(
                f"{a} {json.dumps(c['setting'])}{'' if c['floor_met'] else ' (floor not met)'}" for a, c in chosen.items()))
        elif json.loads(path.read_text()) != sel:
            raise Stop(f"{path.name} is frozen, but the validation runs now give another choice")
        return {"selection": path, "chosen": chosen, "as_rows": rows["as"]}

    def fold(self, symbol: str, f: Fold, signals: dict[str, dict]) -> None:
        primary: dict = {}
        for v in self.variants:
            sig = signals[v.model][symbol, f.test_date]
            t = self.tune(v, symbol, f, sig, primary.get("as_rows")) if v.tunes else primary
            self.test(v, symbol, f, sig, t, primary)
            primary = primary or t

    def test(self, v: Variant, symbol: str, f: Fold, sig: wf.Signal, t: dict, primary: dict) -> None:
        """The test day, once per arm."""
        def job(strategy, arm, label, target=0):
            return self.job(v, strategy, "test", symbol, f, t["chosen"][strategy]["setting"], sig, label, arm, t["selection"], target)

        def record(strategy, arm, done, **extra):
            self.records.append({
                "variant": v.name, "strategy": strategy, "arm": arm, "symbol": symbol, "test_day": f.test_date,
                "val_day": f.val_date, "run": done.dir.relative_to(self.dir).as_posix() if done else None,
                "chosen": t["chosen"][strategy], "reused": False,
                "fold_json": sig.fold_json.relative_to(self.dir).as_posix() if strategy == "as_ml" else None, **extra})
        plan = {"as_ml": job("as_ml", "as", "t-as_ml")}
        if not v.shares_as:
            plan["as"] = job("as", "as", "t-as")
        if v.name == "primary":
            plan["flat"] = job("as", "flat", "t-flat")
        done = dict(zip(plan, self.run_jobs(list(plan.values()))))
        record("as", "as", done.get("as") or primary["as_done"], reused=v.shares_as)
        record("as_ml", "as", done["as_ml"])
        if v.name != "primary":
            return
        t["as_done"] = done["as"]
        record("as", "flat", done["flat"])
        if target := done["as_ml"].summary["fills"]:
            fm = self.run_jobs([job("as", "fill_matched", "t-fill-matched", target)])[0]
            m = fm.summary["fill_matched"]
            record("as", "fill_matched", fm, matched=m["matched"], status=m["status"])
        else:
            record("as", "fill_matched", None, matched=False, status="AS+ML had no fills to match")

    def run(self) -> None:
        runs, signals = {}, {}
        for m in self.models:
            runs[m.exp_id], signals[m.exp_id] = self.signals(m)
        for n, (s, f) in enumerate(self.folds, 1):
            self.log(f"fold {n}/{len(self.folds)}: {s} test {f.test_date}, validation {f.val_date}")
            self.fold(s, f, signals)
        for m in self.models:
            log = self.dir / "signals" / m.exp_id / "score.txt"
            self._wait_orphan(log)
            self._child(wf.score_command(runs[m.exp_id]), log, f"scoring the {m.variant} model")
        uses = [e for e in wf.ledger_lines(self.opt.ledger) if e["stage"] == "simulate" and e.get("sim_index", 0) == 0]
        write_json(self.dir / "finished.json", {
            "run_id": self.dir.name, "finished_utc": f"{datetime.now(timezone.utc):%Y-%m-%dT%H:%M:%SZ}",
            "git_commit": wf.git_state(self.opt.root)[0], "prereg_sha256": self.pre.sha256, "prereg": self.pre.raw,
            "min_fills_per_day": self.floor, "test_day_uses": len(uses),
            "test_day_repeats": sum(bool(e["n_previous"]) for e in uses), "records": self.records})
        self.log(f"finished: {len(self.records)} test results, {len(uses)} uses of test days in the ledger")


# --- opening and continuing -------------------------------------------------------------

def _code_hash() -> str:
    """The Python that decides results. mmsim.exe is copied into the run directory."""
    here = Path(__file__).resolve().parent
    files = [*sorted((here / "ml").glob("*.py")), *sorted((here / "data").glob("*.py")), here / "prereg.py", here / "wf_adapter.py",
             Path(__file__).resolve()]
    return hashlib.sha256(b"".join(p.read_bytes() for p in files)).hexdigest()


class _Lock:
    """Held by the operating system, so it cannot outlive a killed driver."""

    def __init__(self, path: Path):
        path.parent.mkdir(parents=True, exist_ok=True)
        self.f = open(path, "a+b")
        for _ in range(50):  # Windows may release the lock of a killed process a little late
            try:
                self.f.seek(0)
                if os.name == "nt":
                    import msvcrt
                    msvcrt.locking(self.f.fileno(), msvcrt.LK_NBLCK, 1)
                else:
                    import fcntl
                    fcntl.flock(self.f, fcntl.LOCK_EX | fcntl.LOCK_NB)
                return
            except OSError:
                time.sleep(0.1)
        self.f.close()
        raise Stop("another run_walkforward is active in this repository")

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        self.f.close()


def open_run(opt: Options, pre: wf.Prereg) -> tuple[Evaluation, bool]:
    """The latest run of this pre-registration, else a new one. True if it is already finished."""
    ev = Evaluation(opt, pre)
    old = [p.parent for p in sorted(opt.runs.glob("*_walkforward*/plan.json"))
           if json.loads(p.read_text())["prereg_sha256"] == pre.sha256]
    d = old[-1] if old and not opt.new_run else None
    if d and (d / "finished.json").exists():
        ev.dir = d
        return ev, True
    if bad := ev.problems():
        raise Stop("not ready:\n  " + "\n  ".join(bad))
    if d:
        plan = json.loads((d / "plan.json").read_text())
        for what, now in (("code_sha256", _code_hash()), ("exe_sha256", sha256(d / "mmsim.exe"))):
            if plan[what] != now:
                raise Stop(f"{d.name} was started with other code ({what}). Go back to commit {plan['git_commit']}, "
                           f"or start again with --new-run and --rerun-reason")
        ev.dir = d
        ev.log("continuing")
        return ev, False
    inputs = {}
    for s, day in ev.days_used():
        p = feature_path(opt.feature_dir, s, day)
        inputs |= {q.name: file_hash(q) for q in (p, p.with_suffix(".json"), ev.evt(s, day)) if q.exists()}
    d = make_run_dir(opt.runs, "walkforward")
    shutil.copy2(opt.exe, d / "mmsim.exe")
    write_json(d / "plan.json", {"run_id": d.name, "prereg_sha256": pre.sha256, "git_commit": wf.git_state(opt.root)[0],
                                 "code_sha256": _code_hash(), "exe_sha256": sha256(d / "mmsim.exe"), "inputs": inputs,
                                 "command": sys.argv, "plan": ev.plan()})
    ev.dir = d
    ev.log(f"new evaluation {d.name}")
    return ev, False


def assumed_prereg(opt: Options) -> wf.Prereg:
    """For --dry-run before anything is frozen: the proposed grids on every later day on disk."""
    cfg = json.loads((opt.root / "configs" / "as_default.json").read_text())
    days = {s: sorted(d for p in opt.data_dir.glob(f"{s}_*.evt") if (d := int(p.stem.split("_")[1])) not in DEV_DATES)
            for s in DEV_SYMBOLS}
    return wf.Prereg({"test_days": days, "primary_config": cfg, "grids": proposed_prereg_grids(), "horizon_us": 1,
                      "model": {}, "min_fills_per_day": 1})


def print_plan(ev: Evaluation) -> None:
    p = ev.plan()
    print(f"{'symbol':8} {'train':>10} {'validation':>11} {'test':>9} {'val runs':>9} {'test runs':>10} {'hours':>6}")
    for r in p["folds"]:
        print(f"{r['symbol']:8} {len(r['train']):>5} days {r['val']:>11} {r['test']:>9} {r['validation_runs']:>9} "
              f"{r['test_runs']:>10} {r['hours']:>6.1f}")
    n, free = p["runs"], p["memory_for_runs_gb"]
    print(f"variants: {', '.join(v.name for v in ev.variants)}")
    print(f"total: {n['train']} trainings, {n['validation']} validation runs, {n['test']} test runs; about {p['hours']:.0f} h "
          f"with the {max(0, free):.1f} GB free for runs now")
    note = "  -- more than is free now: the driver would wait, then stop" if p["largest_run_gb"] > free else ""
    print(f"largest run: {p['largest_run_gb']:.1f} GB{note}")


def execute(opt: Options) -> int:
    ev = None
    if os.name == "nt":
        ctypes.windll.kernel32.SetThreadExecutionState(0x80000001)  # no sleep until this process ends
    try:
        with _Lock(opt.runs / ".walkforward.lock"):
            if not opt.prereg.exists():
                raise Stop(f"no pre-registration {opt.prereg} (SPEC 7.1)")
            ev, finished = open_run(opt, wf.Prereg.load(opt.prereg))
            if finished:
                print(f"already finished: {ev.dir}")
            else:
                ev.run()
            return 0
    except (Stop, ValueError, KeyError, OSError, RuntimeError) as e:
        text = f"stopped: missing key {e}" if isinstance(e, KeyError) else f"stopped: {e}"
        ev.log(text) if ev else print(text, flush=True)
        return 3


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(prog="mmml.run_walkforward", description=__doc__.split("\n")[0])
    ap.add_argument("--dry-run", action="store_true", help="print the plan and what is missing; writes nothing")
    ap.add_argument("--prereg", type=Path, help="default: configs/prereg.json")
    ap.add_argument("--max-workers", type=int, default=5)
    ap.add_argument("--headroom-gb", type=float, default=1.5, help="memory to leave free")
    ap.add_argument("--memory-wait-min", type=float, default=60, help="stop after waiting this long for memory")
    ap.add_argument("--rerun-reason", help="allow a logged repeat of test runs that were cut off or failed")
    ap.add_argument("--new-run", action="store_true", help="do not continue the existing run of this pre-registration")
    a = ap.parse_args(argv)
    opt = Options(prereg=a.prereg, max_workers=a.max_workers, headroom_gb=a.headroom_gb, memory_wait_min=a.memory_wait_min,
                  rerun_reason=a.rerun_reason, new_run=a.new_run)
    if not a.dry_run:
        return execute(opt)
    if opt.prereg.exists():
        ev = Evaluation(opt, wf.Prereg.load(opt.prereg))
        bad = ev.problems()
    else:
        print(f"NO PRE-REGISTRATION at {opt.prereg}: assuming the proposed grids, no ablations, every later day on disk")
        ev, bad = Evaluation(opt, assumed_prereg(opt)), ["no frozen pre-registration"]
    print_plan(ev)
    print("not ready:\n  " + "\n  ".join(bad) if bad else "ready")
    return 0


if __name__ == "__main__":
    sys.exit(main())
