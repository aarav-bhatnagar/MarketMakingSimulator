"""Can losing fills be recognised before they happen? Development days only, no test day.

Takes the fills of plain AS runs, labels each with what it earned after H seconds (entry at our price,
exit at the mid, less the maker entry fee) and trains LightGBM on earlier development days to rank the
fills of a later one. Features come from the last 100 ms grid row at least LAG before the fill, so the
quote could still have been pulled. The exit is free here, so every figure is an optimistic bound: a
real exit also pays a fee. Fills are taken as given; a filter would change which fills occur.

    PYTHONPATH=python python scripts/fill_quality_study.py <out-dir>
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
WIDTHS, GAMMA = (0.5, 1.0, 2.0, 3.0), 0.1
HORIZONS = (1, 10, 60, 300)
LAG_US, FEE_BP, BLOCK_US = 200_000, 2.0, 600_000_000
PARAMS = dict(objective="l2", num_leaves=15, min_data_in_leaf=200, learning_rate=0.03, lambda_l2=1.0,
              feature_fraction=0.8, seed=42, deterministic=True, force_row_wise=True, num_threads=6, verbosity=-1)
ROUNDS = 200  # fixed: no early stopping, so no day is used to choose it


def load(sym: str, day: int) -> pd.DataFrame:
    meta = json.loads((ROOT / f"data/features/{sym}_{day}.json").read_text())
    f = np.load(ROOT / f"data/features/{sym}_{day}.npy", mmap_mode="r")
    col = {c: i for i, c in enumerate(meta["columns"])}
    ts, mid = np.asarray(f[:, col["ts_us"]]).astype(np.int64), np.asarray(f[:, col["mid"]]) / meta["tick_size"]
    if np.nanmedian(mid) < 1000:
        raise SystemExit("unexpected mid unit")
    gaps = meta.get("gaps_us") or meta.get("gaps") or []
    parts = []
    with (STUDY / "results.csv").open() as h:
        rows = [r for r in csv.DictReader(h) if r["symbol"] == sym and int(r["date"]) == day and float(r["gamma_bp"]) == GAMMA
                and float(r["requote_bps"]) == 0 and int(float(r["max_age_ms"])) == 5000 and float(r["extra_bps"]) in WIDTHS]
    assert len(rows) == len(WIDTHS), (sym, day, len(rows))
    for r in rows:
        d = pd.read_csv(STUDY / "runs" / r["run_id"] / "fills.csv")
        d = d[d["source"] != "liquidation"].copy()
        d["width"] = float(r["extra_bps"])
        parts.append(d)
    d = pd.concat(parts, ignore_index=True).sort_values("local_ts_us", kind="stable").reset_index(drop=True)
    t, sg = d["local_ts_us"].to_numpy(), np.where(d["side"] == "buy", 1.0, -1.0)
    px = d["px_ticks"].to_numpy(float)
    i = np.searchsorted(ts, t - LAG_US, side="right") - 1
    ok = i >= 0
    X = np.asarray(f[np.maximum(i, 0)])
    out = {"symbol": sym, "day": day, "ts": t, "width": d["width"], "side": sg}
    # A feature with a direction is turned so that positive means "in favour of this fill".
    signed = {"microprice_minus_mid_ticks"} | {c for c in FULL_FEATURES if c.startswith(("obi", "ofi", "tfi", "ret"))}
    for c in FULL_FEATURES:
        v = X[:, col[c]]
        out[c] = v * sg if c in signed else v
    out["dist_bp"] = (mid[np.maximum(i, 0)] - px) * sg / px * 1e4  # distance of our quote from the mid then
    for h in HORIZONS:
        j = np.searchsorted(ts, t + h * 1_000_000, side="left")
        good = j < len(ts)
        m = mid[np.minimum(j, len(ts) - 1)]
        for a, b in gaps:
            good &= ~((t - LAG_US <= b) & (t + h * 1_000_000 >= a))
        out[f"y{h}"] = np.where(good, (m - px) * sg / px * 1e4 - FEE_BP, np.nan)
    return pd.DataFrame(out)[ok]


def block_ci(y: np.ndarray, ts: np.ndarray, rng) -> tuple[float, float]:
    """95% interval of a mean from resampled 10-minute blocks."""
    _, g = np.unique(ts // BLOCK_US, return_inverse=True)
    s, n = np.bincount(g, y), np.bincount(g)
    k = rng.integers(0, len(n), (2000, len(n)))
    return tuple(np.percentile(s[k].sum(1) / n[k].sum(1), [2.5, 97.5]))


def main() -> None:
    out = Path(sys.argv[1])
    out.mkdir(parents=True, exist_ok=True)
    rng, rows, imp = np.random.default_rng(42), [], []
    feats = [*FULL_FEATURES, "dist_bp"]
    for sym in ("BTCUSDT", "ETHUSDT"):
        data = {d: load(sym, d) for d in DAYS}
        for train, test in (((20241201, 20250101), 20250201), ((20241201, 20250101, 20250201), 20250301)):
            tr, te = pd.concat([data[d] for d in train]), data[test]
            for h in HORIZONS:
                a, b = tr.dropna(subset=[f"y{h}"]), te.dropna(subset=[f"y{h}"])
                lo, hi = np.percentile(a[f"y{h}"], [0.5, 99.5])
                # Each width counts equally, so that the many fills of tight quotes do not dominate.
                w = 1.0 / a.groupby("width")["side"].transform("size")
                m = lgb.train(PARAMS, lgb.Dataset(a[feats], a[f"y{h}"].clip(lo, hi), weight=w / w.mean()), ROUNDS)
                p, cut_p = m.predict(b[feats]), m.predict(a[feats])
                imp.append({"symbol": sym, "test": test, "h": h, **dict(zip(feats, m.feature_importance("gain").round(1)))})
                y, ts = b[f"y{h}"].to_numpy(), b["ts"].to_numpy()
                wd = b["width"].to_numpy()
                for width in (0.0, *WIDTHS):  # 0 = all widths
                    s = np.ones(len(b), bool) if width == 0 else wd == width
                    q = np.percentile(p[s], [50, 80, 90, 95])
                    picks = {"all": s, "best 50%": s & (p >= q[0]), "best 20%": s & (p >= q[1]), "best 10%": s & (p >= q[2]),
                             "best 5%": s & (p >= q[3]), "predicted > 0": s & (p > 0), "worst 20%": s & (p <= np.percentile(p[s], 20))}
                    for name, k in picks.items():
                        n = int(k.sum())
                        l, u = block_ci(y[k], ts[k], rng) if n >= 30 else (np.nan, np.nan)
                        rows.append([sym, test, h, width, name, n, y[k].mean() if n else np.nan, l, u,
                                     pd.Series(p[s]).corr(pd.Series(y[s]), method="spearman")])
    r = pd.DataFrame(rows, columns=["symbol", "date", "horizon_s", "width_bp", "pick", "fills", "net_bp", "lo", "hi", "ic"])
    r.to_csv(out / "results.csv", index=False)
    pd.DataFrame(imp).to_csv(out / "importance.csv", index=False)
    (out / "config.json").write_text(json.dumps({"params": PARAMS, "rounds": ROUNDS, "lag_us": LAG_US, "fee_bp": FEE_BP,
                                                 "widths": WIDTHS, "gamma_bp": GAMMA, "fills_from": STUDY.name}, indent=1))
    print(f"finished: {out}")


main()
