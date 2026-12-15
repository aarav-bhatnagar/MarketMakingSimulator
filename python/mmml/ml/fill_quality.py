"""Fill-quality model: the expected net result in bp of a fill of our quote, per side (SPEC 6).

Trained on the fills of plain AS runs of earlier days. The label of a fill is what it earned after
``horizon_s``: entry at our price, exit at the mid, less the maker fee. The features are those of the
last grid row at least ``LAG_US`` before the fill, so that the quote could still have been pulled,
turned by side so that positive means "in favour of this fill", plus ``dist_bp``, the distance of our
price from the mid of that row.

The distance quoted depends on our inventory and the volatility, which only the simulator knows.
The stream therefore holds predictions at the distances ``DIST_BP``, and mmsim interpolates at its
own target price.
"""

from __future__ import annotations

from dataclasses import dataclass
from pathlib import Path

import lightgbm as lgb
import numpy as np
import pandas as pd

from .featio import FULL_FEATURES, FeatureDay
from .predict import signal_rows

LAG_US, FEE_BP = 200_000, 2.0
DIST_BP = (0.0, 0.5, 1.0, 1.5, 2.0, 2.5, 3.0, 4.0, 5.0, 6.0, 8.0, 12.0)
SIGNED = {"microprice_minus_mid_ticks"} | {c for c in FULL_FEATURES if c.startswith(("obi", "ofi", "tfi", "ret"))}
FEATURES = (*FULL_FEATURES, "dist_bp")
PARAMS = dict(objective="l2", num_leaves=15, min_data_in_leaf=200, learning_rate=0.03, lambda_l2=1.0,
              feature_fraction=0.8, seed=42, deterministic=True, force_row_wise=True, num_threads=6, verbosity=-1)
ROUNDS = 200  # fixed: no early stopping, so no day is used to choose it


def side_features(x: np.ndarray, sign: np.ndarray | float) -> np.ndarray:
    """``x`` (rows by FULL_FEATURES) with the directional columns turned by side (+1 bid, -1 ask)."""
    out = np.array(x, dtype=np.float64)
    for j, c in enumerate(FULL_FEATURES):
        if c in SIGNED:
            out[:, j] *= sign
    return out


def fill_table(day: FeatureDay, fills: pd.DataFrame, horizon_s: int) -> pd.DataFrame:
    """Features and label ``y`` of every maker fill; fills without a valid label are dropped."""
    d = fills[fills["source"] != "liquidation"].sort_values("local_ts_us", kind="stable")
    ts, mid = day.ts_us, day.col("mid") / day.meta["tick_size"]
    t, px = d["local_ts_us"].to_numpy(), d["px_ticks"].to_numpy(float)
    sg = np.where(d["side"] == "buy", 1.0, -1.0)
    i = np.searchsorted(ts, t - LAG_US, side="right") - 1
    j = np.searchsorted(ts, t + horizon_s * 1_000_000, side="left")
    ok = (i >= 0) & (j < len(ts))
    for a, b in day.gaps:
        ok &= ~((t - LAG_US <= b) & (t + horizon_s * 1_000_000 >= a))
    i, j = np.maximum(i, 0), np.minimum(j, len(ts) - 1)
    cols = [day.meta["columns"].index(c) for c in FULL_FEATURES]
    out = pd.DataFrame(side_features(np.asarray(day.data[i])[:, cols], sg), columns=list(FULL_FEATURES))
    out["dist_bp"] = (mid[i] - px) * sg / px * 1e4
    out["y"] = (mid[j] - px) * sg / px * 1e4 - FEE_BP
    out["ts"], out["side"] = t, sg
    return out[ok & np.isfinite(out["y"]) & np.isfinite(out["dist_bp"])].reset_index(drop=True)


def train(fills: pd.DataFrame, shuffle_seed: int | None = None) -> lgb.Booster:
    """``fills`` needs FEATURES, ``y`` and ``width``; each width has the same total weight.

    ``shuffle_seed`` permutes the labels over all training fills (negative control).
    """
    y = fills["y"].to_numpy()
    if shuffle_seed is not None:
        y = np.random.default_rng(shuffle_seed).permutation(y)
    w = 1.0 / fills.groupby("width")["y"].transform("size").to_numpy()
    y = np.clip(y, *np.percentile(y, [0.5, 99.5]))
    return lgb.train(PARAMS, lgb.Dataset(fills[list(FEATURES)].to_numpy(), y, weight=w / w.mean()), ROUNDS)


def predict(model: lgb.Booster, fills: pd.DataFrame) -> np.ndarray:
    return model.predict(fills[list(FEATURES)].to_numpy())


@dataclass
class GridPrediction:
    ts_us: np.ndarray
    mid_ticks: np.ndarray
    bid: np.ndarray  # (rows, len(DIST_BP))
    ask: np.ndarray


def predict_grid(model: lgb.Booster, day: FeatureDay) -> GridPrediction:
    """Predictions at every grid row that has a valid book, for every distance in DIST_BP."""
    rows = signal_rows(day)
    x = np.asarray(day.data[rows])[:, [day.meta["columns"].index(c) for c in FULL_FEATURES]]
    sides = []
    for sign in (1.0, -1.0):
        xs = np.column_stack([side_features(x, sign), np.zeros(len(x))])
        p = np.empty((len(x), len(DIST_BP)), np.float32)
        for k, dist in enumerate(DIST_BP):
            xs[:, -1] = dist
            p[:, k] = model.predict(xs)
        sides.append(p)
    return GridPrediction(day.ts_us[rows], day.col("mid")[rows] / day.meta["tick_size"], *sides)


def interpolate(nodes: np.ndarray, values: np.ndarray, dist: np.ndarray) -> np.ndarray:
    """Row-wise linear interpolation, constant outside the nodes (mirrors SigStream::fill_net_bp)."""
    nodes = np.asarray(nodes, dtype=float)
    d = np.clip(dist, nodes[0], nodes[-1])
    k = np.clip(np.searchsorted(nodes, d, side="left"), 1, len(nodes) - 1)
    w = (d - nodes[k - 1]) / (nodes[k] - nodes[k - 1])
    r = np.arange(len(d))
    return (1 - w) * values[r, k - 1] + w * values[r, k]


def crossfit(fills: pd.DataFrame, shuffle_seed: int | None = None, folds: int = 5) -> np.ndarray:
    """Predictions of the training fills, each from a model that did not see its hour.

    In-sample predictions are too spread out, above all for the few fills of wide quotes, and
    their upper quantiles would keep far fewer later fills than intended.
    """
    hour = fills["ts"].to_numpy() // 3_600_000_000
    fold = (hour % folds).astype(int)
    out = np.empty(len(fills))
    for k in range(folds):
        out[fold == k] = predict(train(fills[fold != k], shuffle_seed), fills[fold == k])
    return out


def gate(pred: np.ndarray, keep: float, band_sd: float) -> dict[str, float]:
    """mmsim's ``as.fill_gate`` values that keep about a share ``keep`` of fills with predictions ``pred``.

    The hysteresis band is ``band_sd`` standard deviations wide and centred on the quantile.
    """
    h = band_sd * float(np.std(pred))
    return {"min_net_bp": float(np.quantile(pred, 1.0 - keep)) - h / 2, "hysteresis_bp": h}


def load_fills(path: Path) -> pd.DataFrame:
    return pd.read_csv(path, usecols=["local_ts_us", "exch_ts_us", "side", "px_ticks", "source", "qty_lots", "position_after_lots"])
