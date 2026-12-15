"""``.sig`` signal streams, version 2 (SPEC 3.2): writer, reader, and a CLI.

Layout (little-endian). The first 32 bytes are the v1 header, unchanged, so a v1 reader
recognises the file by magic and rejects it by version::

    Header (128 bytes)
      char[8]   magic            = "MMSIG001"
      uint32    version          = 2
      uint32    date             = YYYYMMDD
      char[16]  symbol           (NUL-padded ASCII)
      int64     horizon_us       label horizon the model was trained on
      int64     model_latency_us nominal latency at write time (provenance; see below)
      uint64    n_records
      char[32]  model_id         (NUL-padded ASCII, e.g. "BTCUSDT_20250601")
      uint8[32] model_sha256     raw SHA-256 of the serialised model
      uint8[8]  reserved         (zero)
    Record (16 bytes) x n_records, ts_us non-decreasing, value finite
      int64     ts_us            feature snapshot time T (local, unshifted)
      float32   value            s_hat: predicted forward mid log-return over horizon_us
      uint32    reserved         (zero)

**Visibility.** ``visible_ts = ts_us + model_latency_us``. The record holds the *unshifted*
feature time so one file serves every latency in a sweep. The consumer (``mmsim``, via
``mmsim::SigStream``) adds the latency it is configured with and must log that value;
``model_latency_us`` in the header is only the producer's nominal value. Never shift
``ts_us`` before writing: the latency would be applied twice.

**Version 3** holds fill-quality predictions (SPEC 6): the v2 header with version 3 and the node
count K as a uint32 in the first 4 reserved bytes, then K float32 distances in bp (increasing),
then records of 16 + 8 K bytes: int64 ``ts_us``, float32 mid at ``ts_us`` in ticks, uint32
reserved, float32 bid[K], float32 ask[K], the expected net result in bp of a fill of our bid or
ask at each distance from that mid. The visibility rule is the same.

Version 1 files (32-byte header, no metadata; ``mmml.data.evt.write_sig``) are still read.

CLI::

    .venv\\Scripts\\python -m mmml.ml.sigio from-run results/runs/<run_id> [--model-latency-us 1000]
    .venv\\Scripts\\python -m mmml.ml.sigio info FILE.sig
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import struct
from dataclasses import dataclass
from pathlib import Path

import numpy as np

from mmml.data.evt import SIG_DTYPE, SIG_HEADER, SIG_MAGIC

SIG_V2, SIG_V3 = 2, 3
SIG_V3_MAX_NODES = 64
SIG_V2_HEADER = struct.Struct("<8sII16sqqQ32s32s8s")
assert SIG_V2_HEADER.size == 128
DEFAULT_MODEL_LATENCY_US = 1000  # SPEC 7, A1-S5


@dataclass(frozen=True)
class SigMeta:
    date: int
    symbol: str
    horizon_us: int = 0
    model_latency_us: int = DEFAULT_MODEL_LATENCY_US
    model_id: str = ""
    model_sha256: str = "0" * 64  # hex
    version: int = SIG_V2

    def pack(self, n_records: int) -> bytes:
        sym = self.symbol.encode("ascii")
        mid = self.model_id.encode("ascii")
        if len(sym) > 16:
            raise ValueError(f"symbol too long for 16-byte field: {self.symbol!r}")
        if len(mid) > 32:
            raise ValueError(f"model_id too long for 32-byte field: {self.model_id!r}")
        sha = bytes.fromhex(self.model_sha256)
        if len(sha) != 32:
            raise ValueError("model_sha256 must be 64 hex characters")
        if self.horizon_us < 0 or self.model_latency_us < 0:
            raise ValueError("horizon_us and model_latency_us must be >= 0")
        return SIG_V2_HEADER.pack(SIG_MAGIC, SIG_V2, self.date, sym, self.horizon_us, self.model_latency_us,
                                  n_records, mid, sha, b"\0" * 8)


def write_sig_v2(path: Path, ts_us: np.ndarray, values: np.ndarray, meta: SigMeta) -> Path:
    ts_us = np.asarray(ts_us, dtype=np.int64)
    with np.errstate(over="ignore"):  # overflow to inf is rejected just below
        v32 = np.asarray(values).astype(np.float32)
    if ts_us.shape != v32.shape or ts_us.ndim != 1:
        raise ValueError("ts_us and values must be 1-D arrays of equal length")
    if len(ts_us) and (np.any(np.diff(ts_us) < 0) or ts_us[0] < 0):
        raise ValueError(".sig timestamps must be non-negative and non-decreasing")
    if not np.all(np.isfinite(v32)):
        raise ValueError(".sig values must be finite (after float32 cast)")
    rec = np.zeros(len(ts_us), SIG_DTYPE)
    rec["ts_us"] = ts_us
    rec["value"] = v32
    path = Path(path)
    path.parent.mkdir(parents=True, exist_ok=True)
    tmp = path.with_name(path.name + ".tmp")
    with open(tmp, "wb") as f:
        f.write(meta.pack(len(rec)))
        rec.tofile(f)
    os.replace(tmp, path)
    return path


def sig_v3_dtype(n_nodes: int) -> np.dtype:
    return np.dtype([("ts_us", "<i8"), ("mid_ticks", "<f4"), ("reserved", "<u4"),
                     ("bid", "<f4", (n_nodes,)), ("ask", "<f4", (n_nodes,))])


def write_sig_v3(path: Path, ts_us: np.ndarray, mid_ticks: np.ndarray, dist_bp: np.ndarray, bid: np.ndarray,
                 ask: np.ndarray, meta: SigMeta) -> Path:
    """Fill-quality stream; ``bid`` and ``ask`` have shape (len(ts_us), len(dist_bp))."""
    ts_us, dist = np.asarray(ts_us, dtype=np.int64), np.asarray(dist_bp, dtype=np.float32)
    if dist.ndim != 1 or not 1 <= len(dist) <= SIG_V3_MAX_NODES or not np.all(np.isfinite(dist)) or np.any(np.diff(dist) <= 0):
        raise ValueError(f"dist_bp must hold 1 to {SIG_V3_MAX_NODES} finite, increasing values")
    shape = (len(ts_us), len(dist))
    if ts_us.ndim != 1 or np.shape(mid_ticks) != shape[:1] or np.shape(bid) != shape or np.shape(ask) != shape:
        raise ValueError("ts_us, mid_ticks, bid and ask do not match in shape")
    if len(ts_us) and (np.any(np.diff(ts_us) < 0) or ts_us[0] < 0):
        raise ValueError(".sig timestamps must be non-negative and non-decreasing")
    rec = np.zeros(len(ts_us), sig_v3_dtype(len(dist)))
    rec["ts_us"], rec["mid_ticks"], rec["bid"], rec["ask"] = ts_us, mid_ticks, bid, ask
    if not all(np.all(np.isfinite(rec[k])) for k in ("mid_ticks", "bid", "ask")) or np.any(rec["mid_ticks"] <= 0):
        raise ValueError(".sig values must be finite, and the mid positive")
    head = bytearray(meta.pack(len(rec)))
    struct.pack_into("<I", head, 8, SIG_V3)
    struct.pack_into("<I", head, 120, len(dist))
    path = Path(path)
    path.parent.mkdir(parents=True, exist_ok=True)
    tmp = path.with_name(path.name + ".tmp")
    with open(tmp, "wb") as f:
        f.write(head)
        dist.astype("<f4").tofile(f)
        rec.tofile(f)
    os.replace(tmp, path)
    return path


def read_sig_v3(path: Path) -> tuple[SigMeta, np.ndarray, np.ndarray]:
    """(meta, dist_bp, records) of a version 3 file."""
    buf = Path(path).read_bytes()
    if len(buf) < SIG_V2_HEADER.size:
        raise ValueError(f"{path}: truncated header")
    magic, version, date, sym, hor, lat, n, mid, sha, _ = SIG_V2_HEADER.unpack_from(buf)
    if magic != SIG_MAGIC or version != SIG_V3:
        raise ValueError(f"{path}: not a version 3 .sig")
    k = struct.unpack_from("<I", buf, 120)[0]
    dt, off = sig_v3_dtype(k), SIG_V2_HEADER.size + 4 * k
    if not 1 <= k <= SIG_V3_MAX_NODES or off + n * dt.itemsize != len(buf):
        raise ValueError(f"{path}: size does not match the header")
    meta = SigMeta(date, sym.rstrip(b"\0").decode("ascii"), hor, lat, mid.rstrip(b"\0").decode("ascii"), sha.hex(), SIG_V3)
    return meta, np.frombuffer(buf, "<f4", k, SIG_V2_HEADER.size).copy(), np.frombuffer(buf, dt, offset=off).copy()


def read_sig_any(path: Path) -> tuple[SigMeta, np.ndarray]:
    """Read a v1 or v2 ``.sig``. v1 files get horizon 0, empty model id and a zero hash."""
    buf = Path(path).read_bytes()
    if len(buf) < SIG_HEADER.size:
        raise ValueError(f"{path}: truncated .sig header")
    magic, version, date, sym = SIG_HEADER.unpack_from(buf)
    if magic != SIG_MAGIC:
        raise ValueError(f"{path}: bad .sig magic {magic!r}")
    symbol = sym.rstrip(b"\0").decode("ascii")
    if version == 1:
        hsize, meta, n = SIG_HEADER.size, SigMeta(date, symbol, 0, 0, "", "0" * 64, 1), None
    elif version == SIG_V2:
        if len(buf) < SIG_V2_HEADER.size:
            raise ValueError(f"{path}: truncated v2 header")
        _, _, _, _, hor, lat, n, mid, sha, _ = SIG_V2_HEADER.unpack_from(buf)
        hsize = SIG_V2_HEADER.size
        meta = SigMeta(date, symbol, hor, lat, mid.rstrip(b"\0").decode("ascii"), sha.hex(), SIG_V2)
    else:
        raise ValueError(f"{path}: unsupported .sig version {version}")
    body = len(buf) - hsize
    if body % SIG_DTYPE.itemsize:
        raise ValueError(f"{path}: body size {body} is not a multiple of {SIG_DTYPE.itemsize}")
    if n is not None and n * SIG_DTYPE.itemsize != body:
        raise ValueError(f"{path}: header says {n} records, body holds {body // SIG_DTYPE.itemsize}")
    return meta, np.frombuffer(buf, dtype=SIG_DTYPE, offset=hsize).copy()


def visible_ts(rec: np.ndarray, model_latency_us: int) -> np.ndarray:
    """First local time at which each record may be used (mirrors mmsim::SigStream)."""
    return rec["ts_us"].astype(np.int64) + int(model_latency_us)


# ------------------------------------------------------------------------------------- CLI
def _model_sha256(path: Path) -> str:
    """SHA-256 as in ``FrozenModel.fingerprint``: of the serialised text, utf-8, with ``\\n``
    newlines (walkforward writes it with ``write_text``, which uses CRLF on Windows)."""
    return hashlib.sha256(Path(path).read_text(encoding="utf-8").encode()).hexdigest()


def require_signal(cfg: dict, fold: dict) -> None:
    """Refuse a fold of a walk-forward run that evaluates a real test day without its ``signal``
    line in the official ledger. ``cfg`` is the run's config.json, ``fold`` one folds/*.json."""
    from .rundir import DEFAULT_LEDGER
    from .splits import TestLedger, is_dev_day, is_synthetic_symbol

    s, d = fold["symbol"], fold["test_date"]
    if not (is_dev_day(s, d) or is_synthetic_symbol(s)):
        TestLedger(DEFAULT_LEDGER).require_signal(s, d, fold["model_sha256"], (cfg.get("prereg") or {}).get("sha256"),
                                                  [cfg.get("variant")])


def from_run(run_dir: Path, out_dir: Path | None = None,
             model_latency_us: int = DEFAULT_MODEL_LATENCY_US) -> list[dict]:
    """Re-wrap a walk-forward run's v1 ``.sig`` files (val + test per fold) as v2 with model
    metadata. Checks each source against the hash recorded in its fold json first."""
    from .rundir import file_hash, matches_hash, write_json

    run_dir = Path(run_dir)
    out_dir = Path(out_dir) if out_dir else run_dir / "sig_v2"
    cfg = json.loads((run_dir / "config.json").read_text())
    horizon_us = int(cfg["horizon_us"])
    folds = sorted((run_dir / "folds").glob("*.json"))
    if not folds:
        raise FileNotFoundError(f"no folds/*.json in {run_dir}")
    manifest = []
    for fp in folds:
        rec = json.loads(fp.read_text())
        s, test, val = rec["symbol"], rec["test_date"], rec["val_date"]
        train_dates = rec.get("train_dates") or []
        if not train_dates or not (max(train_dates) < val < test):
            raise ValueError(f"{fp.name}: fold dates violate max(train) < val < test "
                             f"(train max {max(train_dates) if train_dates else None}, val {val}, test {test})")
        require_signal(cfg, rec)
        mpath = Path(rec["model_path"])
        if not mpath.is_absolute() or not mpath.exists():
            mpath = run_dir / "models" / mpath.name
        if _model_sha256(mpath) != rec["model_sha256"]:
            raise ValueError(f"{fp.name}: model_sha256 does not match {mpath}")
        src_dir = run_dir / "sig" / s / f"fold_{test}"
        model_id = mpath.stem
        for role, date in (("val", val), ("test", test)):
            src = src_dir / f"{s}_{date}.{role}.sig"
            if not matches_hash(src, rec["sig"][role]):
                raise ValueError(f"{src}: hash differs from {fp.name}")
            m, r = read_sig_any(src)
            if (m.date, m.symbol) != (date, s):
                raise ValueError(f"{src}: header {m.date} {m.symbol} does not match fold")
            meta = SigMeta(date, s, horizon_us, model_latency_us, model_id, rec["model_sha256"])
            dst = write_sig_v2(out_dir / s / f"fold_{test}" / src.name, r["ts_us"], r["value"], meta)
            manifest.append({"role": role, "symbol": s, "date": date, "test_date": test, "model_id": model_id,
                             "model_sha256": rec["model_sha256"], "n": int(len(r)), **file_hash(dst)})
    write_json(out_dir / "manifest.json", {"run_id": run_dir.name, "horizon_us": horizon_us,
                                           "model_latency_us": model_latency_us, "files": manifest})
    return manifest


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(prog="mmml.ml.sigio", description=__doc__.split("\n")[0])
    sub = ap.add_subparsers(dest="cmd", required=True)
    a1 = sub.add_parser("from-run", help="write v2 .sig files (one per test day, plus val) from a walk-forward run")
    a1.add_argument("run_dir", type=Path)
    a1.add_argument("--out", type=Path, default=None, help="default: RUN_DIR/sig_v2")
    a1.add_argument("--model-latency-us", type=int, default=DEFAULT_MODEL_LATENCY_US)
    a2 = sub.add_parser("info", help="print a .sig header and record summary")
    a2.add_argument("path", type=Path)
    a = ap.parse_args(argv)
    if a.cmd == "from-run":
        man = from_run(a.run_dir, a.out, a.model_latency_us)
        print(f"wrote {len(man)} .sig files ({sum(m['role'] == 'test' for m in man)} test days)")
    else:
        m, r = read_sig_any(a.path)
        span = f"ts {r['ts_us'][0]}..{r['ts_us'][-1]}" if len(r) else "empty"
        print(f"v{m.version} {m.symbol} {m.date} horizon_us={m.horizon_us} latency_us={m.model_latency_us} "
              f"model={m.model_id or '-'} sha={m.model_sha256[:12]} n={len(r)} {span}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
