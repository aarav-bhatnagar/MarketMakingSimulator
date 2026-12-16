"""Does LightGBM forecast the next hour's volatility better than the standard model (HAR)?

Realised variance of an hour = sum of its twelve squared 5-minute log returns, BTC and ETH perpetuals. Both models
forecast its logarithm from data up to the hour's start, are refitted every quarter on all earlier data, and turn the
forecast into a variance in the same way. HAR: least squares on the mean log variance of the last 1, 6, 24 and 168
hours, with hour-of-day and weekend terms. LightGBM: the same inputs plus volume, trade count, taker share, range and
the other coin. Loss: QLIKE, the usual one for volatility; lower is better.

Fixed before any result was seen (2026-12-16), no tuning. Screening rule, 2022-01 to 2023-12: LightGBM has the lower
QLIKE for BOTH coins in BOTH years, and the 95% interval of the difference (bootstrap of 20-day blocks) excludes zero for
both. 2024-01 onwards is the final test (--final), run once, with the same rule.
Corrected after the first screening run and before any later data was downloaded: HAR took its variance correction from
in-sample errors, LightGBM from held-out ones. All models now use held-out errors, and the bootstrap takes blocks of days. linear_all (least squares on
LightGBM's inputs) is reported to show how much of the gain is the inputs; it is not part of the rule.

    .venv/Scripts/python -I scripts/volatility_study.py
"""
import argparse
import io
import json
import subprocess
import zipfile
from datetime import datetime, timezone
from pathlib import Path

import lightgbm as lgb
import numpy as np
import pandas as pd

ROOT = Path(__file__).resolve().parents[1]
PARAMS = dict(objective="regression", num_leaves=31, learning_rate=0.03, min_data_in_leaf=200, feature_fraction=0.7,
              bagging_fraction=0.7, bagging_freq=1, lambda_l2=10.0, verbose=-1, deterministic=True, force_row_wise=True,
              num_threads=8)
ROUNDS, SEEDS = 400, (1, 2, 3)


def minute(s):
    out = []
    for p in sorted((ROOT / f"data/vision/klines/{s}/1m").glob("*.zip")):
        with zipfile.ZipFile(p) as z:
            raw = z.read(z.namelist()[0])
        d = pd.read_csv(io.BytesIO(raw), header=None if raw[:1].isdigit() else 0)
        out.append(d.iloc[:, [0, 2, 3, 4, 7, 8, 10]].to_numpy(float))
    a = np.concatenate(out)
    ms = a[:, 0].astype("int64")
    ms = np.where(ms > 10 ** 14, ms // 1000, ms)  # some newer files use microseconds
    d = pd.DataFrame(a[:, 1:], index=pd.to_datetime(ms, unit="ms"), columns=["high", "low", "close", "qv", "n", "buy"])
    return d[~d.index.duplicated()].sort_index()


def hourly(s):
    m = minute(s)
    c5 = m.close.resample("5min").last()
    r = np.log(c5).diff()
    g = m.resample("1h")
    h = pd.DataFrame({"rv": (r ** 2).resample("1h").sum(min_count=12), "qv": g.qv.sum(), "n": g.n.sum(), "buy": g.buy.sum(),
                      "range": np.log(g.high.max() / g.low.min()), "ret": np.log(c5).resample("1h").last().diff()})
    h["rv"] = h.rv.clip(lower=1e-9)
    return h  # row t covers [t, t + 1 h)


def frame(h, o):
    lv = np.log(h.rv)
    har = pd.DataFrame({f"lv_{n}": lv.rolling(n).mean() for n in (1, 6, 24, 168)})
    ex = {"lqv": np.log1p(h.qv), "lqv_24": np.log1p(h.qv).rolling(24).mean(), "ln": np.log1p(h.n), "buy": h.buy / h.qv,
          "range": h.range, "ret": h.ret, "absret_24": h.ret.abs().rolling(24).max(), "lv_2": lv.shift(1), "lv_3": lv.shift(2),
          "lv_day_ago": lv.shift(23), "lv_week_ago": lv.shift(167), "sd_24": lv.rolling(24).std(),
          "o_lv": np.log(o.rv), "o_lv_24": np.log(o.rv).rolling(24).mean(), "o_ret": o.ret}
    y = lv.shift(-1)  # the next hour
    t = h.index + pd.Timedelta(hours=1)
    cal = pd.get_dummies(t.hour, prefix="h", drop_first=True).set_index(h.index).astype(float)
    cal["weekend"] = (t.day_of_week >= 5).astype(float)
    L = pd.concat([har, cal], axis=1)
    G = pd.concat([har, pd.DataFrame(ex), pd.DataFrame({"hour": t.hour, "dow": t.day_of_week}, index=h.index)], axis=1)
    for f in (L, G):
        f.index = t
    y.index = t
    ok = L.notna().all(axis=1) & G.notna().all(axis=1) & y.notna()
    return L[ok], G[ok], y[ok]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--final", action="store_true", help="the one run on 2024-01 to 2026-11")
    a = ap.parse_args()
    if a.final and list((ROOT / "results/dev_runs").glob("*_volatility-final")):
        raise SystemExit("the final test has already been run")
    git = subprocess.run(["git", "describe", "--always", "--dirty", "--abbrev=12"], cwd=ROOT, capture_output=True, text=True).stdout.strip()
    if a.final and git.endswith("-dirty"):
        raise SystemExit("commit first")
    start, end = ("2024-01-01", "2026-12-01") if a.final else ("2022-01-01", "2024-01-01")
    h = {s: hourly(s) for s in ("BTCUSDT", "ETHUSDT")}
    out = ROOT / "results/dev_runs" / f"{datetime.now(timezone.utc):%Y%m%dT%H%M%SZ}_volatility{'-final' if a.final else ''}"
    out.mkdir(parents=True)
    rows, ok = [], True
    for s, o in (("BTCUSDT", "ETHUSDT"), ("ETHUSDT", "BTCUSDT")):
        L, G, y = frame(h[s], h[o].reindex(h[s].index))
        f = {}
        for q in pd.date_range(start, end, freq="QS", inclusive="left"):
            tr, te = y.index < q - pd.Timedelta(hours=1), (y.index >= q) & (y.index < q + pd.offsets.QuarterBegin(startingMonth=1))
            cut = q - pd.Timedelta(days=90)  # residual variance from the last 90 days of training, held out, for every model
            a1, a2 = tr & (y.index < cut), tr & (y.index >= cut)
            for k, M in (("har", L), ("linear_all", pd.concat([L, G.drop(columns=list(L.columns.intersection(G.columns)) + ["hour", "dow"])], axis=1))):
                fit = lambda i: np.linalg.lstsq(np.c_[np.ones(i.sum()), M[i].to_numpy()], y[i].to_numpy(), rcond=None)[0]  # noqa: B023, E731
                use = lambda b, i: np.c_[np.ones(i.sum()), M[i].to_numpy()] @ b  # noqa: B023, E731
                f.setdefault(k, []).append(pd.Series(use(fit(tr), te) + np.var(y[a2] - use(fit(a1), a2)) / 2, y.index[te]))
            held = lgb.train(PARAMS | {"seed": 1}, lgb.Dataset(G[a1], y[a1]), ROUNDS).predict(G[a2])
            ms = [lgb.train(PARAMS | {"seed": k}, lgb.Dataset(G[tr], y[tr]), ROUNDS) for k in SEEDS]
            p = np.mean([m.predict(G[te]) for m in ms], axis=0) + np.var(y[a2] - held) / 2
            f.setdefault("lgbm", []).append(pd.Series(p, y.index[te]))
        f = {k: pd.concat(v) for k, v in f.items()}
        t = y.reindex(f["har"].index)
        q = pd.DataFrame({k: np.exp(t - v) - (t - v) - 1 for k, v in f.items()})
        r2 = {k: float(1 - ((t - (v - (v - t).mean())) ** 2).sum() / ((t - t.mean()) ** 2).sum()) for k, v in f.items()}
        day = q[["har", "lgbm", "linear_all"]].groupby(q.index.floor("D")).sum().to_numpy()
        rng, n, S = np.random.default_rng(42), len(day), np.empty((10_000, 3))
        for j in range(len(S)):  # stationary bootstrap, mean block 20 days
            new = rng.random(n) < 1 / 20
            new[0] = True
            st, c = np.flatnonzero(new), np.cumsum(new) - 1
            S[j] = day[(rng.integers(0, n, len(st))[c] + np.arange(n) - st[c]) % n].sum(0)
        lo, hi = np.percentile(S[:, 1] / S[:, 0] - 1, [2.5, 97.5])
        yr = q.groupby(q.index.year).mean()
        good = bool(hi < 0 and (yr.lgbm < yr.har).all())
        ok &= good
        rows.append({"symbol": s, "hours": len(q), "qlike_har": q.har.mean(), "qlike_lgbm": q.lgbm.mean(), "qlike_linear_all": q.linear_all.mean(),
                     "change": q.lgbm.mean() / q.har.mean() - 1,
                     "lo": lo, "hi": hi, "vs_linear_all": q.lgbm.mean() / q.linear_all.mean() - 1,
                     **dict(zip(("vs_all_lo", "vs_all_hi"), np.percentile(S[:, 1] / S[:, 2] - 1, [2.5, 97.5]))), "r2_har": r2["har"], "r2_lgbm": r2["lgbm"], **{f"change_{k}": v.lgbm / v.har - 1 for k, v in yr.iterrows()}, "pass": good})
    t = pd.DataFrame(rows)
    t.to_csv(out / "result.csv", index=False)
    (out / "verdict.json").write_text(json.dumps({"git": git, "PASS": bool(ok)}))
    print(out.name, "PASS" if ok else "FAIL")
    print(t.T.to_string())


if __name__ == "__main__":
    main()
