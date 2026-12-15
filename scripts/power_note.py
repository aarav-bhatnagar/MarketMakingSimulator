"""Numbers for results/summary/power_note.md: what eight test dates could detect.

    PYTHONPATH=python .venv/Scripts/python scripts/power_note.py [STUDY_DIR]

Development days only. No AS+ML run is used: the spread of the daily PnL difference between
two AS settings of the tuning study stands in for AS+ML minus AS. Only settings with an extra
half-spread of 2, 3 or 5 bp are compared: the widths that tuning on one day chose on the
development days (results/summary/dev_tuning_as.md).
"""

import itertools
import sys
from pathlib import Path

import numpy as np
import pandas as pd
from scipy import stats as sps

from mmml import stats
from mmml.report import read_minutes
from mmml.tune import REPO

STUDY = Path(sys.argv[1]) if len(sys.argv) > 1 else REPO / "results/dev_runs/20261215T133048Z_tune-as1"
N, POWER, REPS = 8, 0.8, 4000
WIDTHS = (2, 3, 5)


def wilcoxon_mde() -> float:
    """Mean daily difference, in standard deviations, that the exact one-sided 5% test finds
    with 80% power on 8 dates (normal differences)."""
    z = np.random.default_rng(0).standard_normal((REPS, N))
    for d in np.arange(0.5, 2, 0.01):
        if np.mean(sps.wilcoxon(z + d, axis=1, alternative="greater", method="exact").pvalue <= 0.05) >= POWER:
            return float(d)
    raise RuntimeError("no effect size found")


df = pd.read_csv(STUDY / "results.csv")
df = df[df["status"] == "ok"]
cells = sorted(df[df["extra_bps"].isin(WIDTHS)]["cell"].unique())
daily = df.pivot_table(index="date", columns="cell", values="net", aggfunc="mean")[cells]  # mean of the two symbols
level = daily.std(ddof=1)
runs = {(r.cell, r.symbol, r.date): r.run_id for r in df.itertuples() if r.cell in cells}


def panel(cell: str) -> dict:
    p = {k[1:]: read_minutes(STUDY / "runs" / v / "pnl_1min.csv")["mid"] for k, v in runs.items() if k[0] == cell}
    span = {d: (min(x.index[0] for (_, e), x in p.items() if e == d), max(x.index[-1] for (_, e), x in p.items() if e == d))
            for d in daily.index}
    return {k: x.reindex(range(span[k[1]][0], span[k[1]][1] + 1), fill_value=0.0).to_numpy() for k, x in p.items()}


panels = {c: panel(c) for c in cells}
sd, se = [], []
for a, b in itertools.combinations(cells, 2):
    sd.append((daily[b] - daily[a]).std(ddof=1))
    se.append(stats.sharpe_diff_ci(panels[a], panels[b], n_resamples=200, seed=0).se)
sd, se = np.array(sd), np.array(se) * np.sqrt(len(daily) / N)  # the error of 8 dates, from that of 4
d = wilcoxon_mde()
z = sps.norm.ppf(0.975) + sps.norm.ppf(POWER)


def q(x):
    return " / ".join(f"{v:,.1f}" for v in np.quantile(x, [0.1, 0.5, 0.9]))


print(f"{len(cells)} settings with {WIDTHS} bp, {len(sd)} pairs, {len(daily)} dates")
print("settings:", ", ".join(cells))
print(f"daily net PnL per symbol-day, sd over dates, 10/50/90% of settings: {q(level)}")
print(f"mean daily net PnL, 10/50/90% of settings: {q(daily.mean())}")
print(f"paired daily difference, sd over dates, 10/50/90% of pairs: {q(sd)}")
print(f"Wilcoxon, n = {N}, one-sided 5%, power {POWER:.0%}: {d:.2f} sd -> {q(d * sd)} USDT per symbol-day")
print(f"Sharpe difference, standard error on {N} dates: {q(se)}; detectable ({z:.2f} se): {q(z * se)}")
print(f"Sharpe of the settings on the dev days: {q([stats.sharpe(list(p.values())) for p in panels.values()])}")
print("sd from 4 dates, 95% range as a factor:", np.round(np.sqrt(3 / sps.chi2.ppf([0.975, 0.025], 3)), 2))
