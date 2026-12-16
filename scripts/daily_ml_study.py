"""Does LightGBM pick better coins than a simple rule, over days instead of seconds and after costs?

Once a day at 00:00 UTC every liquid Binance USDT perpetual gets a predicted rank for the coming week. The portfolio
is long the top and short the bottom ranks with equal money on both sides, so the direction of the market cancels.
Trades are made at 01:00, one hour after the last price used.

Everything below was fixed before any result was seen (2026-12-16); there is no tuning.
  Universe   40 largest by 30-day quote volume, at least 60 days old; delisted contracts stay in until they end.
  Target     rank of the next 7-day return divided by 30-day volatility. Training ends 9 days before its first use.
  Models     refitted every quarter on all earlier data. LightGBM: mean of 5 seeds, PARAMS below.
  Portfolio  position = prediction rank - 0.5, divided by volatility, net zero, gross 1; mean of the last 7 days' targets.
  Costs      5 bp taker fee + 3 bp slippage on all turnover; funding as actually paid.
  Arms       lgbm; linear (ridge, same inputs); momentum (30-day return, no model); shuffled (lgbm on shuffled labels).
Screening rule, 2022-01 to 2023-12: go on only if lgbm has (1) net Sharpe of at least 1.0, (2) a net gain in both years,
(3) a higher net Sharpe than linear AND momentum, (4) a higher net Sharpe than each of 5 shuffled runs.
Final test, 2024-01 to 2026-11, run once with --final after a commit. The result is confirmed only if (1) the 95% interval
of lgbm's net Sharpe is above zero, (2) so is that of its difference from linear, the "before" of any before/after claim,
and (3) its net Sharpe is higher than momentum's. This study, not the volatility one, decides the project's last attempt.

Corrected after the first screening run and before any later data was downloaded, from contract names only: contracts on
stocks, metals and currencies are left out (configs/non_coins.json), tickers reused for another token are split, hours
without a trade count as closed. Features, model and portfolio are unchanged.

    .venv/Scripts/python -I scripts/daily_ml_study.py
"""
import argparse
import io
import json
import subprocess
import zipfile
from concurrent.futures import ProcessPoolExecutor
from datetime import datetime, timezone
from pathlib import Path

import lightgbm as lgb
import numpy as np
import pandas as pd

ROOT = Path(__file__).resolve().parents[1]
V = ROOT / "data/vision"
NOT_COINS = {"USDCUSDT", "BTCDOMUSDT", "DEFIUSDT", "FOOTBALLUSDT", "BLUEBIRDUSDT", "BUSDUSDT", "TUSDUSDT", "FDUSDUSDT",
             "PAXGUSDT", "XAUTUSDT"}
OTHER = json.loads((ROOT / "configs/non_coins.json").read_text())["contracts"]  # stocks, metals, currencies
TOP, MIN_AGE, HOLD, EMBARGO, COST = 40, 60, 7, 9, 8e-4
PARAMS = dict(objective="regression", num_leaves=15, learning_rate=0.03, min_data_in_leaf=500, feature_fraction=0.7,
              bagging_fraction=0.7, bagging_freq=1, lambda_l2=10.0, verbose=-1, deterministic=True, force_row_wise=True,
              num_threads=8)
ROUNDS, SEEDS = 300, (1, 2, 3, 4, 5)
H, D = pd.Timedelta(hours=1), pd.Timedelta(days=1)


def when(ms):
    ms = ms.astype("int64")
    return pd.to_datetime(np.where(ms > 10 ** 14, ms // 1000, ms), unit="ms")  # some newer files use microseconds


def read(path, cols):
    with zipfile.ZipFile(path) as z:
        raw = z.read(z.namelist()[0])
    head = None if raw[:1].isdigit() else 0
    d = pd.read_csv(io.BytesIO(raw), header=head)
    return d.iloc[:, cols].to_numpy(float)


def files(kind, s, sub=""):
    """Files of a contract, then those of its earlier lives, which Binance renames to <name>SETTLED."""
    return [p for e in ("", "SETTLED", "_SETTLED", "SETTLEDSETTLED") for p in sorted((V / kind / (s + e) / sub).glob("*.zip"))]


def load_symbol(s):
    """Daily tables of a contract. A ticker reused for another token or unit becomes a separate contract, 'NAME#2'."""
    k = np.concatenate([read(p, [0, 1, 4, 7, 10]) for p in files("klines", s, "1h")])
    k = pd.DataFrame(k[:, 1:], index=when(k[:, 0]), columns=["open", "close", "qv", "buy"])
    k = k[k.qv > 0]  # halted or settled: nothing can be traded
    k = k[~k.index.duplicated()].sort_index()
    if s in OTHER:
        k = k[k.index < OTHER[s]]
    if k.empty:
        return {}
    f = [read(p, [0, 2]) for p in files("fundingRate", s)]
    f = np.concatenate(f) if f else np.empty((0, 2))
    f = pd.Series(f[:, 1], index=when(f[:, 0]).round("h"))
    f = f[~f.index.duplicated()].sort_index()
    gap = np.r_[0.0, np.diff(k.index.values) / np.timedelta64(1, "h")]
    jump = np.r_[0.0, np.abs(np.log(k.open.to_numpy()[1:] / k.close.to_numpy()[:-1]))]
    life = np.cumsum((gap >= 2) & (jump > np.log(3)))
    return {s if i == 0 else f"{s}#{i + 1}": daily(k[life == i], f) for i in range(life[-1] + 1)}


def daily(k, f):
    """One row per decision time 00:00 UTC; only bars closed by then."""
    r = np.log(k.close).diff()
    g = (k.index + H).ceil("D")  # a bar that closes at 00:00 belongs to the decision taken then
    d = pd.DataFrame({"close": k.close.groupby(g).last(), "qv": k.qv.groupby(g).sum(), "buy": k.buy.groupby(g).sum(),
                      "rv": np.sqrt((r ** 2).groupby(g).sum()), "down": np.sqrt((r.clip(upper=0) ** 2).groupby(g).sum()),
                      "max_h": r.groupby(g).max(), "bars": k.close.groupby(g).count()})
    d["px"] = k.open.reindex(d.index + H).to_numpy()  # trade price: open of the 01:00 bar
    d["fund"] = f.groupby(f.index.ceil("D")).sum().reindex(d.index).fillna(0.0)  # settled in (t - 24 h, t]
    return d


def panel():
    syms = {p.name.replace("_SETTLED", "").replace("SETTLED", "") for p in (V / "klines").iterdir() if (p / "1h").exists()} - NOT_COINS
    with ProcessPoolExecutor(8) as ex:
        t = {s: d for m in ex.map(load_symbol, sorted(syms)) for s, d in m.items()}
    days = pd.date_range(min(d.index[0] for d in t.values()), max(d.index[-1] for d in t.values()))
    return {c: pd.DataFrame({s: d[c] for s, d in t.items()}).reindex(days) for c in next(iter(t.values())).columns}


def features(P):
    c, lr = P["close"], np.log(P["close"]).diff()
    vol = lr.rolling(30, min_periods=25).std()
    age = c.notna().cumsum()
    qv30 = P["qv"].rolling(30, min_periods=25).mean()
    live = (age >= MIN_AGE) & c.notna() & (P["bars"] == 24) & vol.gt(0) & P["px"].notna()
    uni = qv30.where(live).rank(axis=1, ascending=False) <= TOP
    F = {f"ret_{n}": np.log(c / c.shift(n)) / (vol * np.sqrt(n)) for n in (1, 3, 7, 14, 30, 60)}
    mkt = lr.where(uni).mean(axis=1)
    beta = lr.rolling(60, min_periods=40).cov(mkt).div(mkt.rolling(60, min_periods=40).var(), axis=0)
    F |= {"vol_30": vol, "vol_ratio": lr.rolling(7).std() / vol, "rv_1": P["rv"] / vol, "down": P["down"] / P["rv"],
          "max_h": P["max_h"] / vol, "high_30": c / c.rolling(30).max() - 1, "low_30": c / c.rolling(30).min() - 1,
          "qv_ratio": P["qv"].rolling(3).mean() / qv30, "size": qv30, "illiq": (lr.abs() / P["qv"]).rolling(30).mean(),
          "buy_1": P["buy"] / P["qv"], "buy_7": P["buy"].rolling(7).sum() / P["qv"].rolling(7).sum(),
          "fund_1": P["fund"], "fund_7": P["fund"].rolling(7).mean(), "fund_30": P["fund"].rolling(30).mean(),
          "beta": beta, "age": age.astype(float)}
    F = {k: v.where(uni).rank(axis=1, pct=True) - 0.5 for k, v in F.items()}  # ranks within the day
    m = {"mkt_7": mkt.rolling(7).sum(), "mkt_30": mkt.rolling(30).sum(), "mkt_vol": mkt.rolling(30).std(),
         "disp": lr.where(uni).std(axis=1).rolling(7).mean()}
    F |= {k: pd.DataFrame({s: v for s in c}, index=c.index).where(uni) for k, v in m.items()}
    return F, uni, vol


def book(score, uni, vol):
    """Daily target weights: net zero, gross 1, mean of the last HOLD targets."""
    z = (score.where(uni).rank(axis=1, pct=True) - 0.5) / vol
    z = z.sub(z.mean(axis=1), axis=0)
    w = z.div(z.abs().sum(axis=1), axis=0).fillna(0.0)
    return w.rolling(HOLD, min_periods=1).mean()


def pnl(w, P, start, end):
    """Net return of each day from 01:00 to 01:00. A contract that ends is closed at its last price."""
    px = P["px"].fillna(P["close"]).ffill()
    r = (px.shift(-1) / px - 1).fillna(0.0)
    w = w.where(P["px"].notna(), 0.0)
    fund = P["fund"].shift(-1).fillna(0.0)  # settled in the 24 h after the decision; the 00:00 one was not ours
    gross = (w * r).sum(axis=1)
    drift = (w * (1 + r)).shift(1).fillna(0.0)
    turn = (w - drift).abs().sum(axis=1)
    x = pd.DataFrame({"gross": gross, "funding": -(w * fund).sum(axis=1), "cost": -turn * COST, "turn": turn})
    x["net"] = x.gross + x.funding + x.cost
    return x.loc[start:end]


def sharpe(x):
    return float(x.mean() / x.std() * np.sqrt(365))


def boot(a, b=None, block=20, n=10_000, seed=42):
    """95% interval of the Sharpe ratio, or of a - b on the same days: stationary bootstrap, mean block 20 days."""
    rng, T = np.random.default_rng(seed), len(a)
    X, out = np.c_[a, a if b is None else b], np.empty(n)
    for k in range(n):
        new = rng.random(T) < 1 / block
        new[0] = True
        st = np.flatnonzero(new)
        i = (rng.integers(0, T, len(st))[np.cumsum(new) - 1] + np.arange(T) - st[np.cumsum(new) - 1]) % T
        s = X[i].mean(0) / X[i].std(0, ddof=1)
        out[k] = s[0] if b is None else s[0] - s[1]
    return [float(v) for v in np.percentile(out * np.sqrt(365), [2.5, 97.5])]


def run(start, end, shuffles):
    P = panel()
    F, uni, vol = features(P)
    px = P["px"].fillna(P["close"]).ffill()
    y = np.log(px.shift(-HOLD) / px) / vol
    y = y.where(uni).rank(axis=1, pct=True) - 0.5
    y.iloc[-HOLD:] = np.nan
    stk = lambda v: v.stack(future_stack=True)  # noqa: E731
    X = pd.DataFrame({k: stk(v) for k, v in F.items()})
    Y, keep = stk(y), stk(uni)
    X, Y = X[keep], Y[keep]
    day = X.index.get_level_values(0)
    rng, names = np.random.default_rng(0), list(X.columns)
    Ysh = []
    for _ in range(shuffles):  # labels permuted among the coins of the same day
        Ysh.append(Y.groupby(level=0).transform(lambda v: rng.permutation(v.to_numpy())))
    arms = {a: pd.Series(np.nan, index=X.index) for a in ["lgbm", "linear"] + [f"shuffled{k}" for k in range(shuffles)]}
    gain = np.zeros(len(names))
    for q in pd.date_range(start, end, freq="QS"):
        tr = (day < q - EMBARGO * D) & Y.notna().to_numpy()
        te = (day >= q) & (day < q + pd.offsets.QuarterBegin(startingMonth=1))
        assert day[tr].max() + (HOLD + 1) * D <= q
        for a in arms:
            if a == "linear":
                A, B = X[tr].fillna(0.0).to_numpy(), X[te].fillna(0.0).to_numpy()
                mu, sd = A.mean(0), A.std(0) + 1e-12
                A, B = (A - mu) / sd, (B - mu) / sd
                coef = np.linalg.solve(A.T @ A + 100.0 * np.eye(A.shape[1]), A.T @ Y[tr].to_numpy())
                arms[a][te] = B @ coef
                continue
            t = Y if a == "lgbm" else Ysh[int(a[8:])]
            ds = lgb.Dataset(X[tr], t[tr], free_raw_data=False)
            ms = [lgb.train(PARAMS | {"seed": s}, ds, ROUNDS) for s in (SEEDS if a == "lgbm" else SEEDS[:2])]
            arms[a][te] = np.mean([m.predict(X[te]) for m in ms], axis=0)
            if a == "lgbm":
                gain += sum(m.feature_importance("gain") for m in ms)
    books = {a: book(s.unstack().reindex(index=uni.index, columns=uni.columns), uni, vol) for a, s in arms.items()}
    books["momentum"] = book(F["ret_30"], uni, vol)
    # every arm starts flat at the first evaluated day
    res = {}
    for a, w in books.items():
        w = w.copy()
        w.loc[: pd.Timestamp(start) - D] = 0.0
        res[a] = pnl(w, P, start, end)
    ic = {a: float(pd.concat([s, Y], axis=1).dropna().groupby(level=0).corr("spearman").iloc[0::2, 1].mean())
          for a, s in arms.items()}
    r = P["px"].fillna(P["close"]).ffill()
    r = (r.shift(-1) / r - 1).fillna(0.0)
    w = books["lgbm"].where(P["px"].notna(), 0.0)
    coins = (w * (r - P["fund"].shift(-1).fillna(0.0))).loc[start:end].sum().sort_values()
    return coins[coins != 0], res, ic, dict(sorted(zip(names, (gain / gain.sum()).round(3).tolist()), key=lambda t: -t[1])), uni


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--final", action="store_true", help="the one run on 2024-01 to 2026-11")
    a = ap.parse_args()
    if a.final and list((ROOT / "results/dev_runs").glob("*_daily-ml-final")):
        raise SystemExit("the final test has already been run")
    git = subprocess.run(["git", "describe", "--always", "--dirty", "--abbrev=12"], cwd=ROOT, capture_output=True, text=True).stdout.strip()
    if a.final and git.endswith("-dirty"):
        raise SystemExit("commit first")
    start, end = ("2024-01-01", "2026-11-29") if a.final else ("2022-01-01", "2023-12-30")
    coins, res, ic, gain, uni = run(start, end, 5)
    out = ROOT / "results/dev_runs" / f"{datetime.now(timezone.utc):%Y%m%dT%H%M%SZ}_daily-ml{'-final' if a.final else ''}"
    out.mkdir(parents=True)
    rows = []
    for k, x in res.items():
        lo, hi = boot(x.net.to_numpy())
        eq = (1 + x.net).cumprod()
        rows.append({"arm": k, "sharpe_net": sharpe(x.net), "lo": lo, "hi": hi, "sharpe_gross": sharpe(x.gross),
                     "ret_year": x.net.mean() * 365, "vol_year": x.net.std() * 365 ** 0.5, "max_dd": float((eq / eq.cummax() - 1).min()),
                     "turn_day": x.turn.mean(), "cost_year": x.cost.mean() * 365, "funding_year": x.funding.mean() * 365,
                     "ic": ic.get(k), **{str(y): v for y, v in x.net.groupby(x.index.year).sum().items()}})
        x.to_csv(out / f"{k}.csv")
    t = pd.DataFrame(rows).set_index("arm")
    t.to_csv(out / "arms.csv")
    s = t.sharpe_net
    v = {"git": git, "days": len(res["lgbm"]), "coins_per_day": float(uni.loc[start:end].sum(axis=1).mean()),
         "lgbm_minus": {b: [s.lgbm - s[b], *boot(res["lgbm"].net.to_numpy(), res[b].net.to_numpy())] for b in ("linear", "momentum")},
         "gain": gain}
    years = [c for c in t.columns if c.isdigit()]
    v["pass"] = {"sharpe>=1": bool(s.lgbm >= 1), "all_years": bool((t.loc["lgbm", years] > 0).all()),
                 "beats_rules": bool(s.lgbm > max(s.linear, s.momentum)),
                 "beats_shuffled": bool(s.lgbm > s[[i for i in t.index if i.startswith("shuffled")]].max())}
    if a.final:
        v["pass"] = {"interval_above_zero": rows[0]["lo"] > 0, "beats_linear": v["lgbm_minus"]["linear"][1] > 0,
                     "beats_momentum": bool(s.lgbm > s.momentum)}
    v["PASS"] = all(v["pass"].values())
    coins.to_csv(out / "coins.csv", encoding="utf-8")
    v["coins_before_costs"] = {"n": len(coins), "total": coins.sum(), "best": coins.iloc[-5:].round(3).to_dict(), "worst": coins.iloc[:5].round(3).to_dict()}
    (out / "verdict.json").write_text(json.dumps(v, indent=1))
    print(out.name)
    print(t.round(3).T.to_string())
    print(json.dumps(v))


if __name__ == "__main__":
    main()
