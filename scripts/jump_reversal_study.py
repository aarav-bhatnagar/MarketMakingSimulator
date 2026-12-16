"""Offline check (stage 1): do quotes far from the mid, filled only by jumps, pay when held for minutes?

A bid and an ask rest at delta bp from the mid, re-centred every `refresh` seconds (200 ms old mid at the start).
A quote fills when the mid trades through its price, which is stricter than a touch. The position is closed at the
mid after H seconds. After a fill the quoter stops until the position is closed, so holdings never overlap.
Costs: maker 2 bp in and 2 bp out (best case), or 5 bp out (taker). Development days only.

Rule fixed before the run: go on to a simulation pilot only if, at the best-case 4 bp cost and for one (delta, H),
the mean net per fill is above zero with a 95% interval (one-hour blocks) above zero for BOTH symbols, and the mean
is positive on at least 3 of the 4 days for both. 60 cells are searched, so about one passes for one symbol by luck.

    PYTHONPATH=python python scripts/jump_reversal_study.py
"""
import json
from datetime import datetime, timezone
from pathlib import Path

import numpy as np
import pandas as pd

ROOT = Path(__file__).resolve().parents[1]
DAYS = (20241201, 20250101, 20250201, 20250301)
DELTAS, HOLDS, REFRESH = (5, 10, 15, 20, 30), (60, 300, 900, 1800), (1, 10, 60)


def load(sym, day):
    d = ROOT / "data/features"
    col = json.loads((d / f"{sym}_{day}.json").read_text())["columns"]
    f = np.load(d / f"{sym}_{day}.npy", mmap_mode="r")
    mid = np.where(f[:, col.index("valid")] > 0, f[:, col.index("mid")], np.nan)
    return pd.Series(mid).ffill().to_numpy(), np.asarray(f[:, col.index("ts_us")])


def fills(mid, ts, delta, hold, refresh, start=18_000):
    """(time, side, gross result in bp against the mid at exit) of each fill."""
    n, r, h, i, out = len(mid), refresh * 10, hold * 10, start, []
    while i + r + h < n:
        ref = mid[i - 2]
        w = mid[i:i + r]
        up, dn = ref * (1 + delta * 1e-4), ref * (1 - delta * 1e-4)
        hit = np.flatnonzero((w > up) | (w < dn))
        if not len(hit):
            i += r
            continue
        k = i + int(hit[0])
        s, px = (-1, up) if mid[k] > up else (1, dn)  # sold above, bought below
        out.append((ts[k], s, s * (mid[k + h] / px - 1) * 1e4))
        i = k + h
    return out


def interval(x, t, n=10_000):
    b = np.unique(t // 3_600_000_000, return_inverse=True)[1]
    s, c = np.bincount(b, x), np.bincount(b)
    i = np.random.default_rng(42).integers(0, len(s), (n, len(s)))
    return np.percentile(s[i].sum(1) / c[i].sum(1), [2.5, 97.5])


def main():
    out = ROOT / "results/dev_runs" / f"{datetime.now(timezone.utc):%Y%m%dT%H%M%SZ}_jump-reversal"
    out.mkdir(parents=True)
    rows = []
    for sym in ("BTCUSDT", "ETHUSDT"):
        M = {d: load(sym, d) for d in DAYS}
        for dl in DELTAS:
            for h in HOLDS:
                for r in REFRESH:
                    per = [fills(*M[d], dl, h, r) for d in DAYS]
                    a = np.array([x for p in per for x in p]).reshape(-1, 3)
                    if len(a) < 10:
                        continue
                    lo, hi = interval(a[:, 2], a[:, 0].astype(np.int64))
                    rows.append({"symbol": sym, "delta": dl, "hold_s": h, "refresh_s": r, "fills": len(a),
                                 "gross": a[:, 2].mean(), "lo": lo, "hi": hi,
                                 "days_net_pos": sum(len(p) > 0 and np.mean([x[2] for x in p]) > 4 for p in per)})
    t = pd.DataFrame(rows)
    t["net_maker"], t["net_taker"] = t.gross - 4, t.gross - 7
    t["ok"] = (t.lo > 4) & (t.days_net_pos >= 3)
    t.to_csv(out / "cells.csv", index=False)
    both = t[t.ok].groupby(["delta", "hold_s", "refresh_s"]).size()
    (out / "verdict.json").write_text(json.dumps({"cells": len(t), "ok_one_symbol": int(t.ok.sum()), "pass": bool((both == 2).any())}))
    print(out.name, (out / "verdict.json").read_text())
    print(t.sort_values("net_maker", ascending=False).groupby("symbol").head(8).round(2).to_string(index=False))
    print(t.groupby(["symbol", "delta"])[["fills", "gross", "net_maker"]].mean().round(2))


if __name__ == "__main__":
    main()
