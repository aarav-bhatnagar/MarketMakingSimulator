"""Full-file BLAKE2b hashes of every data file (SPEC section 9, audit A1-S11).

Usage: python -m mmml.data.hashes [--dirs data/bin data/features]
Writes data/hashes.json: {relative_path: {"blake2b": hex, "bytes": n, "mtime_ns": t}}.
Files whose size and mtime are unchanged since the last run are not re-hashed.
"""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
CHUNK = 16 << 20


def blake2b_file(path: Path) -> str:
    h = hashlib.blake2b(digest_size=32)
    with open(path, "rb") as f:
        while chunk := f.read(CHUNK):
            h.update(chunk)
    return h.hexdigest()


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("--dirs", nargs="+", default=["data/bin", "data/features"])
    ap.add_argument("--out", default="data/hashes.json")
    a = ap.parse_args()
    out = ROOT / a.out
    db = json.loads(out.read_text()) if out.exists() else {}
    n_new = 0
    for d in a.dirs:
        for p in sorted((ROOT / d).glob("*")):
            if p.suffix not in (".evt", ".sig", ".npy") or not p.is_file():
                continue
            rel = p.relative_to(ROOT).as_posix()
            st = p.stat()
            old = db.get(rel)
            if old and old["bytes"] == st.st_size and old["mtime_ns"] == st.st_mtime_ns:
                continue
            db[rel] = {"blake2b": blake2b_file(p), "bytes": st.st_size, "mtime_ns": st.st_mtime_ns}
            n_new += 1
            out.write_text(json.dumps(db, indent=1, sort_keys=True))
    out.write_text(json.dumps(db, indent=1, sort_keys=True))
    print(f"hashes: {len(db)} files ({n_new} hashed now) -> {out}")


if __name__ == "__main__":
    main()
