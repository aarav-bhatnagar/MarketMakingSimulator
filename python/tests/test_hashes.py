"""SPEC 9: input hashes cover the whole file and come from the shared cache."""

import hashlib
import json
import os

from mmml.data import hashes
from mmml.ml.rundir import file_hash, matches_hash


def test_file_hash_covers_the_middle_of_the_file(tmp_path):
    p = tmp_path / "a.evt"
    buf = bytearray(3 << 20)
    p.write_bytes(buf)
    a = file_hash(p)
    assert a == {"path": str(p), "size": 3 << 20, "blake2b": hashlib.blake2b(buf, digest_size=32).hexdigest()}
    old = {"size": 3 << 20, "sha256_head_tail_1mb": hashlib.sha256(bytes(2 << 20)).hexdigest()}
    assert matches_hash(p, a) and matches_hash(p, old)  # a run recorded before the change
    buf[3 << 19] = 1  # neither in the first nor in the last 1 MB
    p.write_bytes(buf)
    assert file_hash(p)["blake2b"] != a["blake2b"] and not matches_hash(p, a)


def test_cache_is_used_for_data_files_only(tmp_path, monkeypatch):
    cache, calls, real = tmp_path / "data" / "hashes.json", [], hashes.blake2b_file
    monkeypatch.setattr(hashes, "CACHE", cache)
    monkeypatch.setattr(hashes, "blake2b_file", lambda p: calls.append(p) or real(p))
    (tmp_path / "data" / "features").mkdir(parents=True)
    f, g = tmp_path / "data" / "features" / "x.npy", tmp_path / "x.npy"
    for p in (f, g):
        p.write_bytes(b"1")
    cache.write_text(json.dumps({"data/bin/other.evt": {"blake2b": "0", "bytes": 1, "mtime_ns": 1}}))
    a = [hashes.cached_blake2b(f) for _ in range(3)]
    assert len(calls) == 1 and len(set(a)) == 1
    assert set(json.loads(cache.read_text())) == {"data/bin/other.evt", "data/features/x.npy"}  # same keys as main()
    f.write_bytes(b"2")
    os.utime(f, ns=(1, 1))
    assert hashes.cached_blake2b(f) != a[0] and len(calls) == 2
    hashes.cached_blake2b(g), hashes.cached_blake2b(g)
    assert len(calls) == 4
