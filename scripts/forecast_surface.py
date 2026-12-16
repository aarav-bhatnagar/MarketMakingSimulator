"""Average LightGBM forecast and average actual move of the next second, by order-book imbalance and spread,
BTC and ETH together.

Data of the site's Figure 3.1. Each of the eight test days is predicted by the model that was trained on earlier days for
the final evaluation, so every forecast is out of sample. Only averages over many moments are written: no market data.

    .venv/Scripts/python scripts/forecast_surface.py results/runs/20261216T135029Z_walkforward
"""
import json
import sys
from pathlib import Path

import lightgbm as lgb
import numpy as np

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "python"))
from mmml.ml.featio import load_day  # noqa: E402
from mmml.ml.labels import day_labels  # noqa: E402

BINS, GROUPS = 10, ((1, 1), (2, 2), (3, 4), (5, 8))  # spreads in ticks; wider ones are rare, so they are pooled
EDGES = np.linspace(-1, 1, BINS + 1)


def totals(run: Path, symbol: str) -> tuple[np.ndarray, int]:
    """Count, sum of forecasts, sum of the moves in every cell, and the number of moments."""
    sig = next(run.glob("signals/sig-*/2*_sig-*"))
    names = json.loads((sig / "config.json").read_text())["train"]["features"]
    out, total = np.zeros((3, len(GROUPS) * BINS)), 0
    for p in sorted((sig / "models").glob(f"{symbol}_*.txt")):
        day = load_day(ROOT / f"data/features/{p.stem}.npy")
        lab = day_labels(day, 1_000_000)
        s, x = np.round(day.col("spread_ticks")[lab.rows]), day.col("obi_1")[lab.rows]
        g = np.full(len(s), -1)
        for k, (lo, hi) in enumerate(GROUPS):
            g[(s >= lo) & (s <= hi)] = k
        ok = (g >= 0) & np.isfinite(x)
        total += len(ok)
        rows = lab.rows[ok]
        pred = lgb.Booster(model_str=p.read_text()).predict(np.column_stack([day.col(c)[rows] for c in names]))
        move = lab.y[ok] * 1e4  # bp; the model is trained in the same unit
        cell = g[ok] * BINS + np.clip(np.digitize(x[ok], EDGES) - 1, 0, BINS - 1)
        out += [np.bincount(cell, w, out.shape[1]) for w in (None, pred, move)]
    return out, total


def main():
    run = Path(sys.argv[1])
    parts = [totals(run, s) for s in ("BTCUSDT", "ETHUSDT")]
    (n, f, y), total = sum(p[0] for p in parts), sum(p[1] for p in parts)
    grid = lambda a: np.round(a.reshape(len(GROUPS), BINS), 4).tolist()  # noqa: E731
    d = {"run_id": run.name, "moments": total, "one_tick_share": round(n[:BINS].sum() / total, 4),
         "obi": ((EDGES[1:] + EDGES[:-1]) / 2).round(3).tolist(), "spreads": [f"{a}–{b}" if b > a else str(a) for a, b in GROUPS],
         "forecast": grid(f / n), "actual": grid(y / n), "n": n.reshape(len(GROUPS), BINS).astype(int).tolist()}
    (ROOT / "site/src/data/forecastSurface.json").write_text(json.dumps(d, ensure_ascii=False), encoding="utf-8")
    print(total, d["one_tick_share"], *[f"{k}\n" + "\n".join(" ".join(f"{v:9.3f}" for v in r) for r in d[k]) for k in ("forecast", "actual", "n")], sep="\n")


if __name__ == "__main__":
    main()
