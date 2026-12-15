"""Full-file BLAKE2b hashes of every data file (SPEC section 9, audit A1-S11).

Usage: python -m mmml.data.hashes [--dirs data/bin data/features]
Writes data/hashes.json: {relative_path: {"blake2b": hex, "bytes": n, "mtime_ns": t}}.
Files whose size and mtime are unchanged since the last run are not re-hashed.
``cached_blake2b`` gives run directories the same hashes from the same cache.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
CACHE = ROOT / "data" / "hashes.json"
CHUNK = 16 << 20
HASHED_SUFFIXES = (".evt", ".sig", ".npy")


def blake2b_file(path: Path) -> str:
    h = hashlib.blake2b(digest_size=32)
    with open(path, "rb") as f:
        while chunk := f.read(CHUNK):
            h.update(chunk)
    return h.hexdigest()


def _load(cache: Path) -> dict:
    return json.loads(cache.read_text()) if cache.exists() else {}


def _store(cache: Path, db: dict) -> None:
    tmp = cache.with_name(f"{cache.name}.{os.getpid()}.tmp")
    tmp.write_text(json.dumps(db, indent=1, sort_keys=True))
    os.replace(tmp, cache)


def _fresh(entry: dict | None, st: os.stat_result) -> bool:
    return bool(entry) and entry["bytes"] == st.st_size and entry["mtime_ns"] == st.st_mtime_ns


def cached_blake2b(path: Path, cache: Path | None = None) -> str:
    """Full-file hash. Data files next to the cache (data/**) are hashed once per (size, mtime);
    any other file is hashed on every call."""
    cache, path = Path(cache or CACHE), Path(path).resolve()
    if path.suffix not in HASHED_SUFFIXES or not path.is_relative_to(cache.parent.resolve()):
        return blake2b_file(path)
    rel, st = path.relative_to(cache.parent.resolve().parent).as_posix(), path.stat()
    if _fresh(old := _load(cache).get(rel), st):
        return old["blake2b"]
    h = blake2b_file(path)
    _store(cache, _load(cache) | {rel: {"blake2b": h, "bytes": st.st_size, "mtime_ns": st.st_mtime_ns}})
    return h


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("--dirs", nargs="+", default=["data/bin", "data/features"])
    ap.add_argument("--out", default="data/hashes.json")
    a = ap.parse_args()
    out = ROOT / a.out
    db = _load(out)
    n_new = 0
    for d in a.dirs:
        for p in sorted((ROOT / d).glob("*")):
            if p.suffix not in HASHED_SUFFIXES or not p.is_file():
                continue
            rel = p.relative_to(ROOT).as_posix()
            st = p.stat()
            if _fresh(db.get(rel), st):
                continue
            db[rel] = {"blake2b": blake2b_file(p), "bytes": st.st_size, "mtime_ns": st.st_mtime_ns}
            n_new += 1
            _store(out, db)
    _store(out, db)
    print(f"hashes: {len(db)} files ({n_new} hashed now) -> {out}")


if __name__ == "__main__":
    main()
