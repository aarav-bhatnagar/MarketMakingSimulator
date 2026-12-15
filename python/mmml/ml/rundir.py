"""Run directories (SPEC 9): results/runs/<timestamp>_<name>/ with config, git hash,
engine version, input-file hashes and outputs."""

from __future__ import annotations

import hashlib
import json
import subprocess
from datetime import datetime, timezone
from pathlib import Path

import numpy as np

from mmml.data.hashes import blake2b_file, cached_blake2b

REPO_ROOT = Path(__file__).resolve().parents[3]
DEFAULT_RUNS_DIR = REPO_ROOT / "results" / "runs"
DEFAULT_PREREG = REPO_ROOT / "configs" / "prereg.json"
DEFAULT_LEDGER = REPO_ROOT / "results" / "test_ledger.jsonl"
DEFAULT_DEV_LEDGER = REPO_ROOT / "results" / "dev_ledger.jsonl"
_MB = 1 << 20


def file_hash(path: Path) -> dict:
    """SPEC 9 input hash: size and BLAKE2b of the whole file (cached for files under data/)."""
    path = Path(path)
    return {"path": str(path), "size": path.stat().st_size, "blake2b": cached_blake2b(path)}


def matches_hash(path: Path, rec: dict) -> bool:
    """Is ``path`` the file that ``rec`` (from ``file_hash``) describes? Dev runs before
    2026-12-15 recorded the SHA-256 of the first and last 1 MB instead; those still compare."""
    path = Path(path)
    if path.stat().st_size != rec["size"]:
        return False
    if "blake2b" in rec:
        return blake2b_file(path) == rec["blake2b"]
    h = hashlib.sha256()
    with open(path, "rb") as f:
        h.update(f.read(_MB))
        if rec["size"] > _MB:
            f.seek(max(_MB, rec["size"] - _MB))
            h.update(f.read(_MB))
    return h.hexdigest() == rec["sha256_head_tail_1mb"]


def git_info(repo: Path = REPO_ROOT) -> dict:
    def run(*args: str) -> str | None:
        try:
            r = subprocess.run(["git", *args], cwd=repo, capture_output=True, text=True, timeout=30)
            return r.stdout.strip() if r.returncode == 0 else None
        except (OSError, subprocess.SubprocessError):
            return None

    # The test ledger is tracked and grows with every run, so it alone does not count (as in mmsim).
    status = run("status", "--porcelain", "--", ".", ":(exclude)results/test_ledger.jsonl")
    return {"commit": run("rev-parse", "HEAD") or "unknown", "dirty": bool(status) if status is not None else None}


def make_run_dir(runs_dir: Path, name: str) -> Path:
    stamp = datetime.now(timezone.utc).strftime("%Y%m%dT%H%M%SZ")
    base = Path(runs_dir) / f"{stamp}_{name}"
    p, k = base, 1
    while True:
        try:
            p.mkdir(parents=True, exist_ok=False)
            return p
        except FileExistsError:
            k += 1
            p = base.with_name(f"{base.name}_{k}")


def _default(o):
    if isinstance(o, (np.integer,)):
        return int(o)
    if isinstance(o, (np.floating,)):
        return float(o)
    if isinstance(o, np.ndarray):
        return o.tolist()
    if isinstance(o, Path):
        return str(o)
    raise TypeError(f"not JSON serialisable: {type(o)}")


def write_json(path: Path, obj) -> None:
    path = Path(path)
    path.parent.mkdir(parents=True, exist_ok=True)
    tmp = path.with_name(path.name + ".tmp")
    tmp.write_text(json.dumps(obj, indent=1, default=_default, allow_nan=False))
    tmp.replace(path)


def prereg_info(path: Path | None = DEFAULT_PREREG) -> dict | None:
    """Full SHA-256 of the pre-registration file (SPEC 7.1), or None if it does not exist."""
    if path is None or not Path(path).exists():
        return None
    return {"path": str(path), "sha256": hashlib.sha256(Path(path).read_bytes()).hexdigest()}
