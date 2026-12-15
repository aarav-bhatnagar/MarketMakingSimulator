"""Why does the maker lose? Offline diagnostics on development days only.

1. Markouts of AS fills by how the fill happened (source) and by horizon.
2. How large a forecast can be at each horizon: SD of the move, IC and SD of a LightGBM forecast, and
   what trading only the strongest forecasts would earn before fees.
    PYTHONPATH=python python scripts/diagnose_losses.py <out-dir>
"""
import csv, json, sys
from pathlib import Path
import lightgbm as lgb
import numpy as np
import pandas as pd
from mmml.ml.featio import FULL_FEATURES

ROOT = Path(__file__).resolve().parents[1]
STUDY = ROOT / "results/dev_runs/20261215T133048Z_tune-as1"
DAYS = (20241201, 20250101, 20250201, 20250301)
SYMS = ("BTCUSDT", "ETHUSDT")


def feats(sym, day):
    meta = json.loads((ROOT / f"data/features/{sym}_{day}.json").read_text())
    f = np.load(ROOT / f"data/features/{sym}_{day}.npy", mmap_mode="r")
    c = {x: i for i, x in enumerate(meta["columns"])}
    return meta, f, c, np.asarray(f[:, c["ts_us"]]).astype(np.int64), np.asarray(f[:, c["mid"]])


def markouts(out):
    rows = list(csv.DictReader((STUDY / "results.csv").open()))
    acc = []
    for sym in SYMS:
        for day in DAYS:
            meta, _, _, ts, mid = feats(sym, day)
            for x in (0.0, 1.0, 2.0, 3.0, 5.0):
                r = next(r for r in rows if r["symbol"] == sym and int(r["date"]) == day and float(r["gamma_bp"]) == 0.1
                         and float(r["requote_bps"]) == 0 and float(r["max_age_ms"]) == 5000 and float(r["extra_bps"]) == x)
                d = pd.read_csv(STUDY / "runs" / r["run_id"] / "fills.csv")
                d = d[d.source != "liquidation"]
                sg, px = np.where(d.side == "buy", 1.0, -1.0), d.px_ticks.to_numpy(float) * meta["tick_size"]
                t = d.local_ts_us.to_numpy()
                e = pd.DataFrame({"symbol": sym, "day": day, "width": x, "source": d.source.to_numpy(), "qty": d.qty_lots.to_numpy()})
                for h in (-1.0, -0.1, 0.1, 1, 10, 60, 300, 1800):
                    j = np.searchsorted(ts, t + int(h * 1e6), side="left" if h > 0 else "right") - (0 if h > 0 else 1)
                    ok = (j >= 0) & (j < len(ts))
                    e[f"{h:g}s"] = np.where(ok, (mid[np.clip(j, 0, len(ts) - 1)] - px) * sg / px * 1e4, np.nan)
                acc.append(e)
    a = pd.concat(acc)
    cols = [c for c in a.columns if c.endswith("s") and c[0] in "-0123456789"]
    print("Mean edge of a fill against the mid, bp, BEFORE fees, at times around the fill")
    print(a.groupby(["symbol", "width"])[cols].mean().round(2).to_string())
    g = a.groupby(["symbol", "width", "source"])
    print(g[cols].mean().round(2).assign(n=g.size()).to_string())
    a.groupby(["symbol", "day", "width", "source"])[cols].agg(["mean", "size"]).to_csv(out / "markouts.csv")


def horizons(out):
    res = []
    P = dict(objective="l2", num_leaves=15, min_data_in_leaf=2000, learning_rate=0.05, lambda_l2=1.0, feature_fraction=0.8,
             seed=42, deterministic=True, force_row_wise=True, num_threads=6, verbosity=-1)
    for sym in SYMS:
        dat = {}
        for d in DAYS:
            meta, f, c, ts, mid = feats(sym, d)
            k = np.arange(18000, len(ts), 10)  # one row a second, after the 30 min warm-up
            s = pd.Series(mid).ffill().to_numpy()
            X = np.column_stack([f[k, c[n]] for n in FULL_FEATURES if not n.startswith("tod")]
                                + [np.log(s[k] / s[np.maximum(k - 10 * w, 0)]) * 1e4 for w in (60, 300, 900)])
            dat[d] = (X, {h: np.where(k + 10 * h < len(ts), np.log(s[np.minimum(k + 10 * h, len(ts) - 1)] / s[k]) * 1e4, np.nan)
                          for h in (1, 5, 30, 60, 300, 900, 1800)})
        for test, tr in ((20250201, DAYS[:2]), (20250301, DAYS[:3])):
            for h in (1, 5, 30, 60, 300, 900, 1800):
                X, y = np.vstack([dat[d][0] for d in tr]), np.concatenate([dat[d][1][h] for d in tr])
                m = ~np.isnan(y)
                b = lgb.train(P, lgb.Dataset(X[m], np.clip(y[m], *np.percentile(y[m], [0.5, 99.5]))), 150)
                Xt, yt = dat[test][0], dat[test][1][h]
                m = ~np.isnan(yt)
                p, yt = b.predict(Xt[m]), yt[m]
                row = {"symbol": sym, "day": test, "h": h, "move_sd": yt.std(), "ic": pd.Series(p).corr(pd.Series(yt), method="spearman"),
                       "pred_sd": p.std()}
                for q in (0.1, 0.01):
                    s = np.abs(p) >= np.quantile(np.abs(p), 1 - q)
                    row[f"gross_top{q:.0%}"] = (np.sign(p[s]) * yt[s]).mean()
                row["share|p|>2bp"] = (np.abs(p) > 2).mean()
                s = np.abs(p) > 2
                row["gross_if|p|>2"] = (np.sign(p[s]) * yt[s]).mean() if s.any() else np.nan
                row["oracle_mean|move|"] = np.abs(yt).mean()
                res.append(row)
    r = pd.DataFrame(res)
    r.to_csv(out / "horizons.csv", index=False)
    print(r.round(3).to_string())


out = Path(sys.argv[1]); out.mkdir(parents=True, exist_ok=True)
markouts(out); horizons(out)
