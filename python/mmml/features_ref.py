"""Slow, independent reference implementation of the C++ features (SPEC 6.1).

Used ONLY to test ``featdump`` (``cpp/src/features.cpp``); training always reads the
featdump output, so features have a single production implementation.

It is deliberately written differently from the C++ engine:
  * the book is two dicts with lazy-deletion heaps for the best prices;
  * windowed sums use per-event contribution lists + prefix sums + ``searchsorted``
    over (t - W, t] instead of the engine's integer time buckets and running sums;
  * the reset rule is expressed as "only contributions / samples of the current snapshot
    epoch count" instead of clearing ring buffers.

CLI (comparison against a featdump output on the first ``--hours`` of a day):

    python -m mmml.features_ref <in.evt> <featdump_prefix> [--hours 1] [--grid-ms 100]
"""

from __future__ import annotations

import argparse
import heapq
import json
import math
import sys
import time
from pathlib import Path

import numpy as np

from mmml.data.evt import FLAG_BATCH_LAST, FLAG_SNAPSHOT, TYPE_BOOK, TYPE_TRADE, read_evt

COLUMNS = [
    "ts_us", "mid", "valid", "obi_1", "obi_3", "obi_5", "obi_10", "microprice_minus_mid_ticks", "spread_ticks",
    "ofi_100ms", "ofi_1s", "ofi_5s", "tfi_1s", "tfi_5s", "tfi_30s", "trade_count_1s", "trade_vol_1s",
    "trade_count_5s", "trade_vol_5s", "rv_ewma", "ret_1s", "ret_5s", "ret_30s", "tod_sin", "tod_cos",
]
C = {name: i for i, name in enumerate(COLUMNS)}
MAX_LOOKBACK_US = 30_000_000
US_PER_DAY = 86_400_000_000


class _Book:
    """Dict-of-levels L2 book with the same snapshot semantics as mmsim::OrderBook."""

    def __init__(self) -> None:
        self.bids: dict[int, int] = {}
        self.asks: dict[int, int] = {}
        self._bh: list[int] = []  # max-heap via negated prices (lazy)
        self._ah: list[int] = []
        self.in_snapshot = False

    def clear(self) -> None:
        self.bids.clear()
        self.asks.clear()
        self._bh.clear()
        self._ah.clear()

    def apply(self, side: int, px: int, qty: int, is_snap: bool) -> bool:
        """Returns True if this row started a new snapshot block."""
        started = False
        if is_snap:
            if not self.in_snapshot:
                self.clear()
                self.in_snapshot = True
                started = True
        else:
            self.in_snapshot = False
        if side > 1 or qty < 0:
            return started
        m = self.bids if side == 0 else self.asks
        if qty == 0:
            m.pop(px, None)
        else:
            if px not in m:
                if side == 0:
                    heapq.heappush(self._bh, -px)
                else:
                    heapq.heappush(self._ah, px)
            m[px] = qty
        return started

    def best_bid(self):
        while self._bh and -self._bh[0] not in self.bids:
            heapq.heappop(self._bh)
        return -self._bh[0] if self._bh else None

    def best_ask(self):
        while self._ah and self._ah[0] not in self.asks:
            heapq.heappop(self._ah)
        return self._ah[0] if self._ah else None

    def depth(self, side: int, n: int) -> int:
        if side == 0:
            return sum(self.bids[p] for p in heapq.nlargest(n, self.bids))
        return sum(self.asks[p] for p in heapq.nsmallest(n, self.asks))


def compute_features_ref(ev: np.ndarray, tick_size: float, grid_ms: int = 100, rv_half_life_s: float = 30.0,
                         end_ts_us: int | None = None) -> tuple[np.ndarray, list[tuple[int, int]]]:
    """Feature rows (n, 25) for events ``ev`` (EVENT_DTYPE), optionally only up to ``end_ts_us``.

    Returns (rows, gaps). ``rows`` already has the offline gap mask applied to ``valid``.
    """
    if 1000 % grid_ms:
        raise ValueError("grid_ms must divide 1000")
    if end_ts_us is not None:
        ev = ev[: int(np.searchsorted(ev["local_ts_us"], end_ts_us, side="right"))]
    if len(ev) == 0:
        return np.zeros((0, len(COLUMNS))), []
    G = grid_ms * 1000
    ts_l = ev["local_ts_us"].tolist()
    px_l = ev["price_ticks"].tolist()
    q_l = ev["qty_lots"].tolist()
    ty_l = ev["type"].tolist()
    sd_l = ev["side"].tolist()
    fl_l = ev["flags"].tolist()

    book = _Book()
    book_started = False
    epoch = 0  # incremented at every snapshot block start
    # contribution lists (ts, epoch-at-time, values)
    ofi_ts, ofi_e, ofi_d = [], [], []
    tr_ts, tr_buy, tr_sell = [], [], []
    ofi_reset_idx, tr_reset_idx = 0, 0
    have_prev = False
    pb = pa = pqb = pqa = 0
    gaps: list[list[int]] = []
    last_nonsnap = -1
    block_midday = False

    samples = []  # per row: dict of instantaneous values + window index bounds + epoch

    first_ts = ts_l[0]
    next_t = -(-first_ts // G) * G

    def take_sample(t: int) -> None:
        b, a = book.best_bid(), book.best_ask()
        rec = {"t": t, "epoch": epoch, "ofi_hi": len(ofi_ts), "ofi_lo": ofi_reset_idx, "tr_hi": len(tr_ts),
               "tr_lo": tr_reset_idx, "s": None, "valid": False}
        if b is not None and a is not None:
            s = b + a
            qb, qa = book.bids[b], book.asks[a]
            rec["s"] = s
            rec["valid"] = b < a
            rec["mid"] = float(s) * 0.5 * tick_size
            obi = []
            for n in (1, 3, 5, 10):
                db, da = book.depth(0, n), book.depth(1, n)
                obi.append((db - da) / (db + da) if db + da else 0.0)
            rec["obi"] = obi
            spread = a - b
            rec["micro"] = float(spread) * float(qb - qa) / (2.0 * float(qa + qb))
            rec["spread"] = float(spread)
        samples.append(rec)

    for i in range(len(ts_l)):
        ts = ts_l[i]
        while next_t < ts:
            take_sample(next_t)
            next_t += G
        typ, flags = ty_l[i], fl_l[i]
        if typ == TYPE_BOOK:
            is_snap = bool(flags & FLAG_SNAPSHOT)
            if is_snap:
                have_prev = False
                if not book.in_snapshot:  # block start (same test the C++ book uses)
                    epoch += 1
                    ofi_reset_idx, tr_reset_idx = len(ofi_ts), len(tr_ts)
                    block_midday = book_started
                    if block_midday:
                        gaps.append([last_nonsnap if last_nonsnap >= 0 else ts, ts])
                if block_midday and gaps:
                    gaps[-1][1] = ts
                book_started = True
            else:
                last_nonsnap = ts
            book.apply(sd_l[i], px_l[i], q_l[i], is_snap)
            if flags & FLAG_BATCH_LAST:
                b, a = book.best_bid(), book.best_ask()
                if b is None or a is None:
                    have_prev = False
                else:
                    qb, qa = book.bids[b], book.asks[a]
                    if have_prev and not is_snap:
                        e = (qb if b >= pb else 0) - (pqb if b <= pb else 0) - (qa if a <= pa else 0) + \
                            (pqa if a >= pa else 0)
                        ofi_ts.append(ts)
                        ofi_e.append(e)
                        ofi_d.append(qb + qa)
                    have_prev = True
                    pb, pa, pqb, pqa = b, a, qb, qa
        elif typ == TYPE_TRADE:
            if not book_started:
                continue
            tr_ts.append(ts)
            tr_buy.append(q_l[i] if sd_l[i] == 0 else 0)
            tr_sell.append(q_l[i] if sd_l[i] != 0 else 0)
    last_ts = ts_l[-1]
    while next_t <= last_ts:
        take_sample(next_t)
        next_t += G

    # ---- windowed sums with prefix sums over contribution lists ----
    def prefix(x):
        return np.concatenate([[0], np.cumsum(np.asarray(x, dtype=np.int64))]).tolist()

    o_ts = np.asarray(ofi_ts, dtype=np.int64)
    t_ts = np.asarray(tr_ts, dtype=np.int64)
    pe, pd, pbuy, psell = prefix(ofi_e), prefix(ofi_d), prefix(tr_buy), prefix(tr_sell)
    n = len(samples)
    out = np.full((n, len(COLUMNS)), np.nan)
    tvec = np.asarray([r["t"] for r in samples], dtype=np.int64)
    lo_ofi = {w: np.searchsorted(o_ts, tvec - w * 1000, side="right").tolist() for w in (100, 1000, 5000)}
    lo_tr = {w: np.searchsorted(t_ts, tvec - w * 1000, side="right").tolist() for w in (1000, 5000, 30000)}

    lam = 0.5 ** (grid_ms / (1000.0 * rv_half_life_s))
    S = W = 0.0
    cur_epoch = None
    lags = {1000: 1000 // grid_ms, 5000: 5000 // grid_ms, 30000: 30000 // grid_ms}
    for k, r in enumerate(samples):
        row = out[k]
        t = r["t"]
        row[C["ts_us"]] = float(t)
        row[C["valid"]] = 1.0 if r["valid"] else 0.0
        if r["s"] is not None:
            row[C["mid"]] = r["mid"]
            for j, name in enumerate(("obi_1", "obi_3", "obi_5", "obi_10")):
                row[C[name]] = r["obi"][j]
            row[C["microprice_minus_mid_ticks"]] = r["micro"]
            row[C["spread_ticks"]] = r["spread"]
        for w, name in ((100, "ofi_100ms"), (1000, "ofi_1s"), (5000, "ofi_5s")):
            lo, hi = max(lo_ofi[w][k], r["ofi_lo"]), r["ofi_hi"]
            cnt = hi - lo if hi > lo else 0
            se = pe[hi] - pe[lo] if cnt else 0
            sd = pd[hi] - pd[lo] if cnt else 0
            row[C[name]] = 2.0 * cnt * se / sd if sd else 0.0
        for w, sfx in ((1000, "1s"), (5000, "5s"), (30000, "30s")):
            lo, hi = max(lo_tr[w][k], r["tr_lo"]), r["tr_hi"]
            if hi > lo:
                buy, sell, cnt = pbuy[hi] - pbuy[lo], psell[hi] - psell[lo], hi - lo
            else:
                buy = sell = cnt = 0
            row[C["tfi_" + sfx]] = (buy - sell) / (buy + sell) if buy + sell else 0.0
            if sfx != "30s":
                row[C["trade_count_" + sfx]] = float(cnt)
                row[C["trade_vol_" + sfx]] = float(buy + sell)
        # returns / rv: only samples of the same snapshot epoch, both valid
        if r["epoch"] != cur_epoch:
            cur_epoch = r["epoch"]
            S = W = 0.0
        cur = r["s"] if r["valid"] else None
        if cur is not None and k >= 1:
            p = samples[k - 1]
            if p["valid"] and p["epoch"] == r["epoch"]:
                x = math.log(float(cur) / float(p["s"]))
                S = lam * S + x * x
                W = lam * W + 1.0
        if W > 0.0:
            row[C["rv_ewma"]] = math.sqrt(S / W * (1000.0 / grid_ms))
        for w, name in ((1000, "ret_1s"), (5000, "ret_5s"), (30000, "ret_30s")):
            lag = lags[w]
            if cur is None or k < lag:
                continue
            p = samples[k - lag]
            if p["valid"] and p["epoch"] == r["epoch"]:
                row[C[name]] = math.log(float(cur) / float(p["s"]))
        sec = float(t % US_PER_DAY) / 1e6
        ang = 2.0 * math.pi * sec / 86400.0
        row[C["tod_sin"]] = math.sin(ang)
        row[C["tod_cos"]] = math.cos(ang)

    # offline gap mask
    for g0, g1 in gaps:
        m = (tvec > g0) & (tvec < g1)
        out[m, C["valid"]] = 0.0
    return out, [tuple(g) for g in gaps]


def compare(a: np.ndarray, b: np.ndarray, rtol: float = 1e-9, atol: float = 1e-12) -> dict[str, dict]:
    """Per-column comparison: NaN patterns must match; values within rtol (or atol near 0)."""
    if a.shape != b.shape:
        raise ValueError(f"shape mismatch {a.shape} vs {b.shape}")
    res = {}
    for j, name in enumerate(COLUMNS):
        x, y = a[:, j], b[:, j]
        nan_x, nan_y = np.isnan(x), np.isnan(y)
        ok = ~nan_x & ~nan_y
        diff = np.abs(x[ok] - y[ok])
        tol = np.maximum(atol, rtol * np.maximum(np.abs(x[ok]), np.abs(y[ok])))
        res[name] = {
            "nan_mismatch": int((nan_x != nan_y).sum()),
            "n_bad": int((diff > tol).sum()),
            "n_exact": int((diff == 0).sum()),
            "n": int(ok.sum()),
            "max_abs": float(diff.max()) if diff.size else 0.0,
        }
    return res


def load_featdump(prefix: str | Path) -> tuple[np.ndarray, dict]:
    prefix = str(prefix)
    return np.load(prefix + ".npy"), json.loads(Path(prefix + ".json").read_text())


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("evt")
    ap.add_argument("prefix", help="featdump output prefix (<prefix>.npy/.json)")
    ap.add_argument("--hours", type=float, default=1.0)
    args = ap.parse_args(argv)
    fd, meta = load_featdump(args.prefix)
    hdr, ev = read_evt(args.evt)
    day0 = int(ev["local_ts_us"][0]) // US_PER_DAY * US_PER_DAY
    end = day0 + int(args.hours * 3600e6)
    t0 = time.perf_counter()
    ref, gaps = compute_features_ref(ev, hdr.tick_size, meta["grid_ms"], meta.get("rv_half_life_s", 30.0), end)
    el = time.perf_counter() - t0
    sub = fd[: len(ref)]
    # The slice ends at `end`; the last C++ row at `end` also only sees events <= end.
    res = compare(sub, ref)
    bad = {k: v for k, v in res.items() if v["n_bad"] or v["nan_mismatch"]}
    print(f"{Path(args.evt).name}: {len(ref)} rows (first {args.hours} h), ref {el:.1f} s, gaps in slice {gaps}")
    for k, v in res.items():
        print(f"  {k:28s} n={v['n']:7d} exact={v['n_exact']:7d} max_abs={v['max_abs']:.3e} "
              f"bad={v['n_bad']} nan_mismatch={v['nan_mismatch']}")
    print("RESULT:", "MATCH" if not bad else f"MISMATCH in {sorted(bad)}")
    return 0 if not bad else 1


if __name__ == "__main__":
    sys.exit(main())
