"""Synthetic order-book market for the public browser demo (SPEC §10 C, M11).

    PYTHONPATH=python .venv/Scripts/python -m mmml.synth_market [--seed 11] [--minutes 16] [--evt FILE]

Writes to site/public/demo/ (tracked, shipped with the site):

    slice.bin.gz   every event (container: cpp/include/mmsim/evt_slice.hpp)
    signal.bin.gz  the imbalance signal below as a .sig v1 image (SPEC §3.2)
    manifest.json  type DemoManifest in site/src/sim/types.ts

--evt also writes the same events as a .evt file plus a .sig next to it, so the native
mmsim can run them (site/scripts/test-sim.mjs --native).

Why synthetic: the Tardis terms (clause 9.2) do not allow recorded data, reformatted data
included, to be passed on. Nothing here reads, resamples or is fitted to recorded events.
Every constant in `Params` was set by hand; the only guides were round numbers of the order
of the aggregate statistics already published in results/summary (book updates about 50 ms
apart, feed latency about 3 ms, tens of trades a second).

The market. A hidden order-flow pressure x (an OU process) does three things: it tilts the
sizes displayed near the touch, it tilts the side of market orders, and it tilts the
direction of the next price move. The book therefore predicts short-term moves mildly, by
construction. Prices move in jumps: market orders sweep the levels in the way and the other
side follows. Activity varies with a slow random volatility factor.

The signal is a formula, not a model. With B and A the total size on the best 5 bid and ask
levels, read from the events with local_ts <= T:
    imbalance I = (B - A) / (B + A),    forecast of the mid move = COEF_TICKS * I ticks,
stored as a log-return (divided by the mid) because that is what .sig files hold.
"""

from __future__ import annotations

import argparse
import gzip
import hashlib
import json
import math
from dataclasses import dataclass
from pathlib import Path

import numpy as np

from mmml.data.evt import EVENT_DTYPE, SIG_DTYPE, EvtHeader, write_evt

MANIFEST_VERSION = 2
MAGIC = b"MMSLC001"
SYMBOL = "SYNTHETIC"  # the site build refuses any other symbol
DATE = 20000101  # not a date of the study; timestamps count from its midnight
DAY0_US = 946_684_800_000_000
TICK, LOT = 0.5, 0.001

SIGNAL_LEVELS = 5
COEF_TICKS = 2.0  # forecast at full imbalance, set by hand
GRID_US = 100_000


@dataclass(frozen=True)
class Params:
    start_px: int = 100_000  # ticks, so a price of 50,000
    depth: int = 60  # levels kept on each side
    batch_us: int = 50_000  # depth message spacing
    latency_us: float = 3000.0  # median feed latency
    latency_sd: float = 0.25  # of its logarithm
    pressure_tau_s: float = 2.0
    pressure_size: float = 0.35  # log-size tilt of the near levels per unit of x
    pressure_trade: float = 0.6  # log-odds that a market order buys, per unit of x
    pressure_move: float = 0.5  # log-odds that the next move is up, per unit of x
    vol_tau_s: float = 60.0
    vol_sd: float = 0.35  # stationary sd of the log activity factor
    moves_per_s: float = 1.5
    mean_move: float = 3.0  # ticks, geometric
    trades_per_s: float = 15.0
    trade_lots: float = 15.0  # median size
    trade_sd: float = 1.2
    touch_lots: float = 2500.0  # median size of a near level
    size_sd: float = 0.7
    p_near: float = 0.35  # chance that each of the first 5 levels is updated in a message
    p_far: float = 0.06  # the same for the deeper levels


def _sigmoid(v: float) -> float:
    return 1.0 / (1.0 + math.exp(-v))


def generate(seed: int = 11, minutes: int = 16, p: Params = Params()) -> np.ndarray:
    """Events sorted by local time, in EVENT_DTYPE. Deterministic in (seed, minutes, p)."""
    rng = np.random.default_rng(seed)
    dt = p.batch_us * 1e-6
    ax, av = math.exp(-dt / p.pressure_tau_s), math.exp(-dt / p.vol_tau_s)
    sx, sv = math.sqrt(1 - ax * ax), p.vol_sd * math.sqrt(1 - av * av)
    x = v = 0.0
    book: tuple[dict[int, int], dict[int, int]] = ({}, {})  # price -> lots
    best = [p.start_px, p.start_px + 1]  # bid, ask
    sign = (-1, 1)  # direction away from the touch
    rows: list[tuple] = []  # (local, exch, qty, px, type, side, flags)
    last_local = 0

    def size(side: int, dist: int) -> int:
        tilt = p.pressure_size * x * (1 if side == 0 else -1) if dist < SIGNAL_LEVELS else 0.0
        shape = 1.0 + min(dist, 30) / 20.0
        return max(1, round(p.touch_lots * shape * math.exp(tilt + p.size_sd * rng.standard_normal())))

    def local_time(exch: int) -> int:
        nonlocal last_local
        last_local = max(last_local + 1, exch + round(p.latency_us * math.exp(p.latency_sd * rng.standard_normal())))
        return last_local

    def emit_book(changes: list[tuple[int, int, int]], exch: int, flags: int) -> None:
        """changes: (qty, px, side). Deletes and decreases come first, so a message never
        shows a crossed book part way through."""
        loc = local_time(exch)
        for i, (q, px, s) in enumerate(changes):
            rows.append((loc, exch, q, px, 0, s, flags | (2 if i == len(changes) - 1 else 0)))

    def trade(exch: int, px: int, q: int, aggressor: int) -> None:
        rows.append((local_time(exch), exch, q, px, 1, aggressor, 2))

    for s in (0, 1):
        for d in range(p.depth):
            book[s][best[s] + sign[s] * d] = size(s, d)
    emit_book([(q, px, s) for s in (0, 1) for px, q in book[s].items()], DAY0_US, 1)

    for k in range(1, int(minutes * 60 / dt)):
        t0 = DAY0_US + (k - 1) * p.batch_us
        before = (dict(book[0]), dict(book[1]))
        activity = math.exp(v)
        # Market orders at the touch during the window.
        n = int(rng.poisson(p.trades_per_s * activity * dt))
        for at in np.sort(rng.integers(1, p.batch_us * 8 // 10, n)):
            agg = 0 if rng.random() < _sigmoid(p.pressure_trade * x) else 1
            s = 1 - agg  # a buy takes the ask side
            q = min(max(1, round(p.trade_lots * math.exp(p.trade_sd * rng.standard_normal()))), book[s][best[s]] // 2)
            if q > 0:
                trade(t0 + int(at), best[s], q, agg)
                book[s][best[s]] -= q
        # A price move: one side is swept, the other follows.
        if rng.random() < p.moves_per_s * activity * dt:
            up = rng.random() < _sigmoid(p.pressure_move * x)
            jump = int(rng.geometric(1 / p.mean_move))
            s = 1 if up else 0
            at = t0 + int(rng.integers(p.batch_us * 8 // 10, p.batch_us * 9 // 10))
            for j in range(jump):
                px = best[s] + sign[s] * j
                trade(at, px, max(1, round(book[s][px] * rng.uniform(0.02, 0.3))), 1 - s)  # the rest is cancelled
                del book[s][px]
            best[s] += sign[s] * jump
            spread = 1 + int(rng.choice(3, p=(0.75, 0.18, 0.07)))
            o = 1 - s
            for px in range(best[o] - sign[o], best[s] - sign[s] * spread - sign[o], -sign[o]):
                book[o][px] = 0  # sized below, once its distance is known
            best[o] = best[s] - sign[s] * spread
            for px in [q for q in book[o] if (q - best[o]) * sign[o] < 0]:
                del book[o][px]
        # Passive flow: some levels are resized, the kept depth moves with the touch.
        for s in (0, 1):
            for d in range(p.depth):
                px = best[s] + sign[s] * d
                if book[s].get(px, 0) == 0 or rng.random() < (p.p_near if d < SIGNAL_LEVELS else p.p_far):
                    book[s][px] = size(s, d)
            for px in [q for q in book[s] if (q - best[s]) * sign[s] >= p.depth]:
                del book[s][px]
        changes = [
            (book[s].get(px, 0), px, s, book[s].get(px, 0) > before[s].get(px, 0))
            for s in (0, 1)
            for px in sorted(before[s].keys() | book[s].keys())
            if book[s].get(px, 0) != before[s].get(px, 0)
        ]
        changes.sort(key=lambda c: c[3])
        if changes:
            emit_book([c[:3] for c in changes], t0 + p.batch_us, 0)
        x = ax * x + sx * rng.standard_normal()
        v = av * v + sv * rng.standard_normal()

    ev = np.zeros(len(rows), EVENT_DTYPE)
    names = ("local_ts_us", "exch_ts_us", "qty_lots", "price_ticks", "type", "side", "flags")
    for name, col in zip(names, zip(*rows)):
        ev[name] = col
    return ev


def imbalance_signal(ev: np.ndarray) -> tuple[np.ndarray, np.ndarray]:
    """(T, log-return forecast) on the 100 ms grid. Reads the events only, in order: the value
    at T uses rows with local_ts <= T and nothing later."""
    book: tuple[dict[int, int], dict[int, int]] = ({}, {})
    ts, val = [], []
    T = (int(ev["local_ts_us"][0]) // GRID_US + 1) * GRID_US
    cols = (ev[c].tolist() for c in ("local_ts_us", "qty_lots", "price_ticks", "type", "side"))
    for loc, q, px, typ, side in zip(*cols):
        while loc > T:
            bid = sorted(book[0], reverse=True)[:SIGNAL_LEVELS]
            ask = sorted(book[1])[:SIGNAL_LEVELS]
            if bid and ask and bid[0] < ask[0]:
                b, a = sum(book[0][i] for i in bid), sum(book[1][i] for i in ask)
                ts.append(T)
                val.append(COEF_TICKS * ((b - a) / (b + a)) / (0.5 * (bid[0] + ask[0])))
            T += GRID_US
        if typ == 0:
            if q:
                book[side][px] = q
            else:
                book[side].pop(px, None)
    return np.array(ts, np.int64), np.array(val, np.float32)


def _leb128(x: np.ndarray) -> bytes:
    """Zigzag LEB128 of a signed integer column."""
    x = x.astype(np.int64)
    u = ((x << 1) ^ (x >> 63)).astype(np.uint64)
    n = np.ones(len(u), np.int64)
    for k in range(1, 10):
        n += u >= np.uint64(1 << (7 * k))
    pos = np.arange(10)[None, :]
    cols = np.stack([(u >> np.uint64(7 * k)) & np.uint64(0x7F) for k in range(10)], axis=1).astype(np.uint8)
    cols[pos < n[:, None] - 1] |= 0x80
    return cols[pos < n[:, None]].tobytes()


def encode_slice(ev: np.ndarray) -> bytes:
    """The container of evt_slice.hpp, before gzip. The header always says SYMBOL."""
    ts, px = ev["local_ts_us"].astype(np.int64), ev["price_ticks"].astype(np.int64)
    cols = [
        _leb128(np.diff(ts, prepend=0)),
        _leb128(ts - ev["exch_ts_us"].astype(np.int64)),
        _leb128(ev["qty_lots"]),
        _leb128(np.diff(px, prepend=0)),
        (ev["type"] | ev["side"] << 1 | ev["flags"] << 2).astype(np.uint8).tobytes(),
    ]
    header = EvtHeader(DATE, SYMBOL, TICK, LOT, len(ev)).pack()
    return MAGIC + header + np.array([len(c) for c in cols], "<u4").tobytes() + b"".join(cols)


def encode_sig(ts: np.ndarray, val: np.ndarray) -> bytes:
    rec = np.zeros(len(ts), SIG_DTYPE)
    rec["ts_us"], rec["value"] = ts, val
    return b"MMSIG001" + np.array([1, DATE], "<u4").tobytes() + SYMBOL.encode().ljust(16, b"\0") + rec.tobytes()


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--seed", type=int, default=11)
    ap.add_argument("--minutes", type=int, default=16)
    ap.add_argument("--warmup-min", type=int, default=5)
    ap.add_argument("--out", type=Path, default=Path("site/public/demo"))
    ap.add_argument("--evt", type=Path, help="also write FILE (.evt) and FILE with suffix .sig")
    a = ap.parse_args(argv)

    ev = generate(a.seed, a.minutes)
    ts, val = imbalance_signal(ev)
    files = {
        "slice.bin.gz": gzip.compress(encode_slice(ev), 9, mtime=0),
        "signal.bin.gz": gzip.compress(encode_sig(ts, val), 9, mtime=0),
    }
    a.out.mkdir(parents=True, exist_ok=True)
    for name, blob in files.items():
        (a.out / name).write_bytes(blob)
    manifest = {
        "version": MANIFEST_VERSION,
        "source": "synthetic",
        "generator": "python/mmml/synth_market.py",
        "seed": a.seed,
        "symbol": SYMBOL,
        "date": DATE,
        "tick_size": TICK,
        "lot_size": LOT,
        "minutes": a.minutes,
        "warmup_min": a.warmup_min,
        "n_events": len(ev),
        "n_trades": int((ev["type"] == 1).sum()),
        "events_sha256": hashlib.sha256(ev.tobytes()).hexdigest(),
        "files": {n: {"bytes": len(b), "sha256": hashlib.sha256(b).hexdigest()} for n, b in files.items()},
        "signal": {"kind": "book imbalance", "levels": SIGNAL_LEVELS, "coef_ticks": COEF_TICKS, "n_records": len(ts)},
    }
    (a.out / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8", newline="\n")
    if a.evt:
        a.evt.parent.mkdir(parents=True, exist_ok=True)
        write_evt(a.evt, ev, DATE, SYMBOL, TICK, LOT)
        a.evt.with_suffix(".sig").write_bytes(encode_sig(ts, val))
    print(f"{len(ev)} events, {manifest['n_trades']} trades, {sum(map(len, files.values())) / 1e6:.2f} MB")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
