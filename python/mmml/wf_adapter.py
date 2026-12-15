"""The one place where the evaluation driver and the report touch the pre-registration, the
test ledger and ``mmml.ml.walkforward``. When those interfaces change, only this file changes.

``walkforward`` runs all folds of one registered model in one go and is asked for it by variant
(``--ablation NAME``). It writes the .sig files; ``--score RUN_DIR`` adds the prediction metrics
once the ledger allows it.

One key of ``configs/prereg.json`` is read that ``load_prereg`` does not require yet (proposed):
``"min_fills_per_day": 100``, the fill floor of SPEC 8.
"""

from __future__ import annotations

import hashlib
import json
import os
import subprocess
import sys
from dataclasses import dataclass
from pathlib import Path

from mmml import prereg as pr
from mmml.ml import sigio
from mmml.ml.featio import FEATURE_SETS
from mmml.ml.splits import TestLedger
from mmml.ml.train import TrainConfig

# model key of the prereg -> option of the walkforward command line
MODEL_OPTIONS = {"model": "--model", "objective": "--objective", "seed": "--seed", "num_threads": "--num-threads",
                 "max_rounds": "--max-rounds", "early_stopping_rounds": "--early-stopping",
                 "train_stride": "--train-stride", "control": "--control"}
# model keys without an option: walkforward always uses the defaults of TrainConfig
FIXED_KEYS = ("label_scale", "huber_delta_sd", "winsor_q")


@dataclass(frozen=True)
class Model:
    """One registered model configuration. Variants with the same configuration share it."""
    exp_id: str
    variant: str  # the first variant that uses it: "primary" or an ablation
    spec: dict

    def command(self, symbols: list[str], feature_dir: Path, runs_dir: Path, ledger: Path, prereg: Path,
                rerun_reason: str | None) -> list[str]:
        s = self.spec
        sets = [k for k, v in FEATURE_SETS.items() if list(v) == s["features"]]
        if not sets:
            raise ValueError(f"prereg: the features of {self.variant} are none of the sets {sorted(FEATURE_SETS)}")
        if bad := [k for k in FIXED_KEYS if s[k] != getattr(TrainConfig(), k)]:
            raise ValueError(f"prereg: walkforward has no option for {', '.join(bad)} of {self.variant}")
        cmd = [sys.executable, "-m", "mmml.ml.walkforward", "--ablation", self.variant, "--symbols", *symbols,
               "--horizon", f"{s['horizon_us']}us", "--features", sets[0], "--feature-dir", str(feature_dir),
               "--runs-dir", str(runs_dir), "--ledger", str(ledger), "--prereg", str(prereg)]
        for k, option in MODEL_OPTIONS.items():
            cmd += [option, str(s[k])]
        cmd += ["--pool"] if s["pool"] else []
        return cmd + (["--rerun-reason", rerun_reason] if rerun_reason else [])


class Prereg:
    """Read access to the frozen pre-registration."""

    def __init__(self, raw: dict, sha256: str | None = None, path: Path | None = None):
        self.raw, self.sha256, self.path = raw, sha256, path

    @classmethod
    def load(cls, path: Path) -> Prereg:
        raw = pr.load_prereg(path)
        return cls(raw, hashlib.sha256(Path(path).read_bytes()).hexdigest(), Path(path))

    @property
    def ablations(self) -> dict:
        return self.raw.get("ablations", {})

    @property
    def test_days(self) -> dict[str, list[int]]:
        return {s: sorted(int(d) for d in ds) for s, ds in self.raw["test_days"].items()}

    @property
    def min_fills(self) -> int:
        v = self.raw.get("min_fills_per_day")
        if type(v) is not int or v < 1:
            raise ValueError("prereg: min_fills_per_day must be a whole number of at least 1")
        return v

    @property
    def claim(self) -> Claim:
        c = self.raw["claim"]
        return Claim(c["bootstrap_ci_level"], c["wilcoxon_max_p"], c["bootstrap_seed"], c["bootstrap_resamples"])

    def models(self) -> dict[str, Model]:
        """The model of every variant, primary first."""
        out, seen = {}, {}
        for name in ("primary", *self.ablations):
            spec = pr.model_spec(self.raw, name)
            eid = pr.model_exp_id(spec)
            out[name] = seen.setdefault(eid, Model(eid, name, spec))
        return out


@dataclass(frozen=True)
class Claim:
    level: float  # of the bootstrap interval
    wilcoxon_max_p: float
    seed: int
    n_resamples: int


def ledger_lines(path: Path) -> list[dict]:
    return TestLedger(path).entries()


@dataclass(frozen=True)
class Signal:
    val_sig: Path
    test_sig: Path
    model_id: str
    model_sha256: str
    horizon_us: int
    fold_json: Path


def find_run(runs_dir: Path, folds: list[tuple[str, int]]) -> Path | None:
    """The newest signal run in ``runs_dir`` that has written every (symbol, test day)."""
    done = [r for r in sorted(Path(runs_dir).glob("*_sig-*"))
            if all((r / "folds" / f"{s}_{d}.json").exists() for s, d in folds)]
    return done[-1] if done else None


def _v2_dir(run: Path) -> Path:
    return run.parent / f"v2_{run.name[:16]}"  # not inside the run: mmsim cannot open paths over 260 characters


def wrap_command(run: Path, latency_us: int) -> list[str] | None:
    """Command that writes the version 2 .sig files of a signal run; None if they are there."""
    if (_v2_dir(run) / "manifest.json").exists():
        return None
    return [sys.executable, "-m", "mmml.ml.sigio", "from-run", str(run), "--out", str(_v2_dir(run)),
            "--model-latency-us", str(latency_us)]


def signals(run: Path, model: Model) -> dict[tuple[str, int], Signal]:
    """The version 2 .sig files of every fold of a signal run."""
    found, out = {}, _v2_dir(run)
    for f in sorted((run / "folds").glob("*.json")):
        rec = json.loads(f.read_text())
        s, day = rec["symbol"], rec["test_date"]
        d = out / s / f"fold_{day}"
        val, test = d / f"{s}_{rec['val_date']}.val.sig", d / f"{s}_{day}.test.sig"
        meta, _ = sigio.read_sig_any(test)
        if meta.horizon_us != model.spec["horizon_us"] or meta.model_sha256 != rec["model_sha256"]:
            raise ValueError(f"{test}: horizon or model differs from the fold record")
        found[s, day] = Signal(val, test, meta.model_id, meta.model_sha256, meta.horizon_us, f)
    return found


def score_command(run: Path) -> list[str]:
    return [sys.executable, "-m", "mmml.ml.walkforward", "--score", str(run)]


def prediction_metrics(fold_json: Path) -> dict | None:
    """Out-of-sample prediction metrics of a test day, or None while they are withheld."""
    return json.loads(Path(fold_json).read_text()).get("test_metrics")


def child_env(root: Path) -> dict:
    """walkforward takes the official ledger from where its package lies, so it must be the
    package of the repository that is evaluated."""
    return {**os.environ, "PYTHONPATH": str(Path(root) / "python")}


def git_state(root: Path) -> tuple[str | None, bool]:
    """(commit, clean), by the same rule as mmsim: changes to the ledger itself do not count."""
    def run(*a):
        return subprocess.run(["git", "--no-optional-locks", "-C", str(root), *a], capture_output=True, text=True)
    head = run("rev-parse", "HEAD")
    st = run("status", "--porcelain", "--", ".", ":(exclude)results/test_ledger.jsonl")
    return head.stdout.strip() if head.returncode == 0 else None, st.returncode == 0 and not st.stdout.strip()
