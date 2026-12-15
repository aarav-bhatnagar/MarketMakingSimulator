"""Can the forecast lower the cost of a trade that must be made anyway? Development days only.

An order to buy (and, separately, to sell) a small amount arrives every 60 s and must be done within a
deadline by crossing the spread. The rule trades as soon as the forecast says the price is about to move
against the order, and otherwise waits. Cost = signed distance of the execution price from the mid at
arrival, in bp. The taker fee is the same for every arm and is left out. The threshold is chosen on
2025-02-01 and used unchanged on 2025-03-01. Execution is at the NEXT 100 ms row after the decision, so
the delay is at least 100 ms minus the 1 ms model latency. No queue is involved: orders take liquidity.
    PYTHONPATH=python python scripts/execution_timing_study.py <out-dir>
"""
import json, sys
from pathlib import Path
import numpy as np
import pandas as pd
from mmml.ml.sigio import read_sig_any

ROOT = Path(__file__).resolve().parents[1]
R = ROOT / "results/dev_runs"
RUNS = {"lgbm-1s": "20261214T193115Z_dev-lgbm-1s", "lgbm-5s": "20261214T193246Z_dev-lgbm-5s"}
TUNE, TEST, EVERY = 20250201, 20250301, 600  # rows of 100 ms between arrivals
THETA_Q = (0.5, 0.6, 0.7, 0.8, 0.9, 0.95, 0.99)  # quantiles of |forecast| on the tuning day
BLOCK = 10  # arrivals per block: 10 minutes


def day(sym, d):
    meta = json.loads((ROOT / f"data/features/{sym}_{d}.json").read_text())
    f = np.load(ROOT / f"data/features/{sym}_{d}.npy", mmap_mode="r")
    c = {x: i for i, x in enumerate(meta["columns"])}
    ts = np.asarray(f[:, c["ts_us"]]).astype(np.int64)
    mid = pd.Series(np.asarray(f[:, c["mid"]])).ffill().to_numpy()
    half = pd.Series(np.asarray(f[:, c["spread_ticks"]])).ffill().to_numpy() * meta["tick_size"] / 2
    s = {"obi_1": np.nan_to_num(np.asarray(f[:, c["obi_1"]]))}
    for k, r in RUNS.items():
        p = R / r / "sig_v2" / sym / "fold_20250301" / f"{sym}_{d}.{'val' if d == TUNE else 'test'}.sig"
        _, rec = read_sig_any(p)
        v = np.zeros(len(ts))
        i = np.searchsorted(ts, rec["ts_us"])
        ok = (i < len(ts)) & (ts[np.minimum(i, len(ts) - 1)] == rec["ts_us"])
        assert ok.mean() > 0.999
        v[i[ok]] = rec["value"][ok]
        s[k] = v
    return mid, half, s


def costs(mid, half, sig, theta, deadline, side, a):
    """Cost in bp of each arrival; also the mean wait in seconds."""
    n = deadline * 10
    W = side * sig[a[:, None] + np.arange(n)] >= theta  # decisions at rows a .. a+n-1
    j = np.where(W.any(1), W.argmax(1), n - 1) if np.isfinite(theta) else np.full(len(a), n - 1)
    x = a + j + 1
    return (side * (mid[x] - mid[a]) + half[x]) / mid[a] * 1e4, j.mean() / 10


def main():
    out = Path(sys.argv[1]); out.mkdir(parents=True, exist_ok=True)
    rng, rows = np.random.default_rng(42), []
    for sym in ("BTCUSDT", "ETHUSDT"):
        D = {d: day(sym, d) for d in (TUNE, TEST)}
        for dl in (5, 10, 30):
            for name in ("lgbm-1s", "lgbm-5s", "obi_1", "shuffled"):
                def arm(d, theta, flip=1.0):
                    mid, half, s = D[d]
                    a = np.arange(18000, len(mid) - 700, EVERY)
                    v = s["lgbm-1s"] if name == "shuffled" else s[name]
                    if name == "shuffled":  # same values, moved by two hours: keeps their distribution and runs
                        v = np.roll(v, 72000)
                    now = [costs(mid, half, v, -np.inf, dl, k, a)[0] for k in (1, -1)]
                    c = [costs(mid, half, v, theta, dl, k, a) for k in (1, -1)]
                    return np.mean(now, 0), np.mean([x[0] for x in c], 0), np.mean([x[1] for x in c])
                v = D[TUNE][2]["lgbm-1s" if name == "shuffled" else name]
                th = np.unique(np.quantile(np.abs(v), THETA_Q))
                best = max(th, key=lambda t: (lambda r: (r[0] - r[1]).mean())(arm(TUNE, t)))
                for d in (TUNE, TEST):
                    now, pol, wait = arm(d, best)
                    g = now - pol
                    b = g[: len(g) // BLOCK * BLOCK].reshape(-1, BLOCK).mean(1)
                    ci = np.percentile(b[rng.integers(0, len(b), (4000, len(b)))].mean(1), [2.5, 97.5])
                    rows.append([sym, dl, name, d, len(g), now.mean(), pol.mean(), g.mean(), *ci, wait])
    r = pd.DataFrame(rows, columns=["symbol", "deadline_s", "signal", "date", "arrivals", "cost_now_bp", "cost_rule_bp",
                                    "saved_bp", "lo", "hi", "wait_s"])
    r.to_csv(out / "results.csv", index=False)
    print(r.round(3).to_string())


main()
