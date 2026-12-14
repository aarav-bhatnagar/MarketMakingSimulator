"""Binary formats shared with the C++ engine (SPEC.md sections 3.1 and 3.2).

These layouts are a contract with ``cpp/include/mmsim/types.hpp``. Change them only
together with SPEC.md and the C++ types, and bump the version.

``.evt``: 64-byte header ``<8sII16sddQ8x`` + n x 32-byte events (little-endian).
``.sig``: 32-byte header ``<8sII16s`` + n x 16-byte records.
"""

from __future__ import annotations

import os
import struct
from dataclasses import dataclass
from pathlib import Path

import numpy as np

# ---------------------------------------------------------------------------------- .evt
EVT_MAGIC = b"MMEVT001"
EVT_VERSION = 1
EVT_HEADER = struct.Struct("<8sII16sddQ8x")
assert EVT_HEADER.size == 64

EVENT_DTYPE = np.dtype(
    {
        "names": ["local_ts_us", "exch_ts_us", "qty_lots", "price_ticks", "type", "side", "flags", "reserved"],
        "formats": ["<i8", "<i8", "<i8", "<i4", "u1", "u1", "u1", "u1"],
        "offsets": [0, 8, 16, 24, 28, 29, 30, 31],
        "itemsize": 32,
    }
)
assert EVENT_DTYPE.itemsize == 32

TYPE_BOOK = 0
TYPE_TRADE = 1
SIDE_BID = 0  # book
SIDE_ASK = 1
SIDE_BUY = 0  # trade aggressor
SIDE_SELL = 1
FLAG_SNAPSHOT = 1 << 0  # row belongs to a snapshot block (book only)
FLAG_BATCH_LAST = 1 << 1  # last row of a run of equal (local_ts, type)


@dataclass(frozen=True)
class EvtHeader:
    date: int  # YYYYMMDD
    symbol: str
    tick_size: float
    lot_size: float
    n_events: int
    version: int = EVT_VERSION

    def pack(self) -> bytes:
        sym = self.symbol.encode("ascii")
        if len(sym) > 16:
            raise ValueError(f"symbol too long for 16-byte field: {self.symbol!r}")
        return EVT_HEADER.pack(EVT_MAGIC, self.version, self.date, sym, self.tick_size, self.lot_size,
                               self.n_events)

    @classmethod
    def unpack(cls, buf: bytes) -> "EvtHeader":
        if len(buf) < EVT_HEADER.size:
            raise ValueError(f"truncated .evt header ({len(buf)} bytes)")
        magic, version, date, sym, tick, lot, n = EVT_HEADER.unpack(buf[: EVT_HEADER.size])
        if magic != EVT_MAGIC:
            raise ValueError(f"bad .evt magic {magic!r}")
        if version != EVT_VERSION:
            raise ValueError(f"unsupported .evt version {version}")
        return cls(date, sym.rstrip(b"\0").decode("ascii"), tick, lot, n, version)


def _atomic_write(path: Path, header: bytes, body: np.ndarray) -> None:
    path = Path(path)
    path.parent.mkdir(parents=True, exist_ok=True)
    tmp = path.with_name(path.name + ".tmp")
    with open(tmp, "wb") as f:
        f.write(header)
        body.tofile(f)
    os.replace(tmp, path)


def write_evt(path: Path, events: np.ndarray, date: int, symbol: str, tick_size: float, lot_size: float) -> EvtHeader:
    if events.dtype != EVENT_DTYPE:
        raise TypeError(f"events must have EVENT_DTYPE, got {events.dtype}")
    hdr = EvtHeader(date, symbol, float(tick_size), float(lot_size), int(len(events)))
    _atomic_write(path, hdr.pack(), np.ascontiguousarray(events))
    return hdr


def read_evt_header(path: Path) -> EvtHeader:
    with open(path, "rb") as f:
        return EvtHeader.unpack(f.read(EVT_HEADER.size))


def read_evt(path: Path, mmap: bool = True) -> tuple[EvtHeader, np.ndarray]:
    """Return (header, events). Events are a read-only memmap unless ``mmap=False``."""
    path = Path(path)
    hdr = read_evt_header(path)
    expected = EVT_HEADER.size + hdr.n_events * EVENT_DTYPE.itemsize
    actual = path.stat().st_size
    if actual != expected:
        raise ValueError(f"{path}: size {actual} != header-implied {expected}")
    if hdr.n_events == 0:
        return hdr, np.zeros(0, EVENT_DTYPE)
    if mmap:
        ev = np.memmap(path, dtype=EVENT_DTYPE, mode="r", offset=EVT_HEADER.size, shape=(hdr.n_events,))
    else:
        ev = np.fromfile(path, dtype=EVENT_DTYPE, offset=EVT_HEADER.size, count=hdr.n_events)
    return hdr, ev


# ---------------------------------------------------------------------------------- .sig
SIG_MAGIC = b"MMSIG001"
SIG_VERSION = 1
SIG_HEADER = struct.Struct("<8sII16s")
assert SIG_HEADER.size == 32

SIG_DTYPE = np.dtype(
    {"names": ["ts_us", "value", "reserved"], "formats": ["<i8", "<f4", "<u4"], "offsets": [0, 8, 12],
     "itemsize": 16}
)
assert SIG_DTYPE.itemsize == 16


@dataclass(frozen=True)
class SigHeader:
    date: int
    symbol: str
    version: int = SIG_VERSION

    def pack(self) -> bytes:
        sym = self.symbol.encode("ascii")
        if len(sym) > 16:
            raise ValueError(f"symbol too long for 16-byte field: {self.symbol!r}")
        return SIG_HEADER.pack(SIG_MAGIC, self.version, self.date, sym)

    @classmethod
    def unpack(cls, buf: bytes) -> "SigHeader":
        if len(buf) < SIG_HEADER.size:
            raise ValueError(f"truncated .sig header ({len(buf)} bytes)")
        magic, version, date, sym = SIG_HEADER.unpack(buf[: SIG_HEADER.size])
        if magic != SIG_MAGIC:
            raise ValueError(f"bad .sig magic {magic!r}")
        if version != SIG_VERSION:
            raise ValueError(f"unsupported .sig version {version}")
        return cls(date, sym.rstrip(b"\0").decode("ascii"), version)


def write_sig(path: Path, ts_us: np.ndarray, values: np.ndarray, date: int, symbol: str) -> SigHeader:
    ts_us = np.asarray(ts_us)
    values = np.asarray(values)
    if ts_us.shape != values.shape or ts_us.ndim != 1:
        raise ValueError("ts_us and values must be 1-D arrays of equal length")
    if len(ts_us) and np.any(np.diff(ts_us) < 0):
        raise ValueError(".sig timestamps must be non-decreasing")
    if not np.all(np.isfinite(values)):
        raise ValueError(".sig values must be finite")
    rec = np.zeros(len(ts_us), SIG_DTYPE)
    rec["ts_us"] = ts_us
    rec["value"] = values
    hdr = SigHeader(date, symbol)
    _atomic_write(path, hdr.pack(), rec)
    return hdr


def read_sig(path: Path) -> tuple[SigHeader, np.ndarray]:
    path = Path(path)
    with open(path, "rb") as f:
        hdr = SigHeader.unpack(f.read(SIG_HEADER.size))
    body = path.stat().st_size - SIG_HEADER.size
    if body % SIG_DTYPE.itemsize:
        raise ValueError(f"{path}: body size {body} is not a multiple of {SIG_DTYPE.itemsize}")
    return hdr, np.fromfile(path, dtype=SIG_DTYPE, offset=SIG_HEADER.size)
