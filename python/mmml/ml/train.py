"""Model fitting for one walk-forward fold (SPEC 6.2, 7).

* LightGBM regression (``l2`` or ``huber``), seeded (``seed``, ``bagging_seed``,
  ``feature_fraction_seed``, ``data_random_seed``), ``deterministic=True``,
  ``force_col_wise=True``, fixed ``num_threads``, CPU (A1-N3).
* Hyperparameters (LightGBM grid point, ridge alpha) are chosen ONCE, globally, on the dev
  days only (``tune_on_dev``: train d_1..d_3, validate d_4, by validation Spearman IC).
* Per fold (``fit_fold``) the hyperparameters are fixed; the validation day d_{i-1} is used
  only for LightGBM early stopping. There is no refit: the model that produced the
  validation predictions is the test model (A1-S7).
* Ridge ablation on the same features: median imputation, winsorisation at training
  quantiles and standardisation, all fitted on the training days only (A1-N2).

The output is a ``FrozenModel``. Nothing here ever sees a test day.
"""

from __future__ import annotations

import hashlib
import json
from dataclasses import asdict, dataclass, field

import lightgbm as lgb
import numpy as np
from sklearn.linear_model import Ridge

from .featio import FEATURE_SETS, FeatureDay
from .labels import day_labels
from .metrics import signal_metrics

DEFAULT_LGBM_GRID: tuple[dict, ...] = (
    {"num_leaves": 15, "min_data_in_leaf": 500, "learning_rate": 0.05, "lambda_l2": 1.0},
    {"num_leaves": 63, "min_data_in_leaf": 500, "learning_rate": 0.05, "lambda_l2": 1.0},
    {"num_leaves": 15, "min_data_in_leaf": 5000, "learning_rate": 0.05, "lambda_l2": 1.0},
    {"num_leaves": 63, "min_data_in_leaf": 5000, "learning_rate": 0.05, "lambda_l2": 1.0},
)
DEFAULT_RIDGE_ALPHAS: tuple[float, ...] = (1e-2, 1.0, 1e2, 1e4)


@dataclass
class TrainConfig:
    model: str = "lgbm"  # lgbm | ridge
    objective: str = "l2"  # l2 | huber (lgbm only)
    feature_set: str = "full"  # key of FEATURE_SETS
    seed: int = 42
    num_threads: int = 8
    max_rounds: int = 2000
    early_stopping_rounds: int = 100
    # Labels are ~1e-5; LightGBM is trained on y * label_scale (basis points) so that the
    # default numeric tolerances and the Huber delta are well conditioned. Predictions are
    # divided back, so the .sig value is always a plain log-return.
    label_scale: float = 1e4
    huber_delta_sd: float = 1.0  # Huber delta = this x std of the scaled training labels
    lgbm_grid: tuple[dict, ...] = DEFAULT_LGBM_GRID
    ridge_alphas: tuple[float, ...] = DEFAULT_RIDGE_ALPHAS
    winsor_q: float = 0.001  # ridge: clip each feature to its [q, 1-q] training quantiles
    train_stride: int = 1  # keep every k-th labelled training row (validation is never thinned)
    control: str = "none"  # none | shuffle (permute all labels the model sees: negative control)

    def __post_init__(self):
        if self.model not in ("lgbm", "ridge"):
            raise ValueError(f"model must be lgbm or ridge, got {self.model!r}")
        if self.objective not in ("l2", "huber"):
            raise ValueError(f"objective must be l2 or huber, got {self.objective!r}")
        if self.feature_set not in FEATURE_SETS:
            raise ValueError(f"feature_set must be one of {sorted(FEATURE_SETS)}")
        if self.control not in ("none", "shuffle"):
            raise ValueError("control must be none or shuffle")
        if self.train_stride < 1:
            raise ValueError("train_stride must be >= 1")
        self.lgbm_grid = tuple(dict(g) for g in self.lgbm_grid)
        self.ridge_alphas = tuple(float(a) for a in self.ridge_alphas)

    @property
    def features(self) -> tuple[str, ...]:
        return FEATURE_SETS[self.feature_set]

    def to_dict(self) -> dict:
        d = asdict(self)
        d["features"] = list(self.features)
        return d


# ------------------------------------------------------------------------------ datasets
@dataclass
class XY:
    X: np.ndarray  # float32 (n, k)
    y: np.ndarray  # float64 forward log-return
    symbol: np.ndarray  # str per row
    date: np.ndarray  # int64 per row
    ts_us: np.ndarray  # int64 feature timestamp t
    target_ts_us: np.ndarray  # int64 label timestamp t + h
    features: tuple[str, ...] = field(default=())

    def __len__(self) -> int:
        return len(self.y)


def day_xy(day: FeatureDay, horizon_us: int, features: tuple[str, ...]) -> XY:
    lab = day_labels(day, horizon_us)
    ts = day.ts_us
    return XY(day.matrix(features, lab.rows), lab.y, np.full(len(lab.y), day.symbol), np.full(len(lab.y), day.date,
              np.int64), ts[lab.rows], ts[lab.target_rows], tuple(features))


def concat_xy(parts: list[XY], stride: int = 1) -> XY:
    if not parts:
        raise ValueError("no data")
    feats = parts[0].features
    assert all(p.features == feats for p in parts)
    sl = slice(None, None, stride)
    return XY(np.concatenate([p.X[sl] for p in parts]), np.concatenate([p.y[sl] for p in parts]),
              np.concatenate([p.symbol[sl] for p in parts]), np.concatenate([p.date[sl] for p in parts]),
              np.concatenate([p.ts_us[sl] for p in parts]), np.concatenate([p.target_ts_us[sl] for p in parts]),
              feats)


# ------------------------------------------------------------------------------ models
@dataclass
class FrozenModel:
    kind: str
    features: tuple[str, ...]
    params: dict
    label_scale: float
    booster_str: str | None = None  # lgbm
    best_iteration: int | None = None
    ridge: dict | None = None  # medians, mean, scale, coef, intercept

    def __post_init__(self):
        self._booster = lgb.Booster(model_str=self.booster_str) if self.booster_str is not None else None

    def predict(self, X: np.ndarray) -> np.ndarray:
        """Predicted forward log-return (unscaled), float64."""
        X = np.asarray(X, dtype=np.float32)
        if self.kind == "lgbm":
            p = self._booster.predict(X, num_iteration=self.best_iteration, num_threads=self.params["num_threads"])
        else:
            r = self.ridge
            Z = np.where(np.isnan(X), np.asarray(r["median"], np.float64), X.astype(np.float64))
            Z = np.clip(Z, np.asarray(r["lo"]), np.asarray(r["hi"]))
            Z = (Z - np.asarray(r["mean"])) / np.asarray(r["scale"])
            p = Z @ np.asarray(r["coef"]) + r["intercept"]
        return np.asarray(p, dtype=np.float64) / self.label_scale

    def serialize(self) -> str:
        if self.kind == "lgbm":
            return self.booster_str
        return json.dumps({"kind": "ridge", "features": list(self.features), "params": self.params,
                           "label_scale": self.label_scale, **self.ridge}, indent=1)

    def fingerprint(self) -> str:
        return hashlib.sha256(self.serialize().encode()).hexdigest()


def _lgbm_base_params(cfg: TrainConfig, y_train_scaled: np.ndarray) -> dict:
    p = {
        "objective": "huber" if cfg.objective == "huber" else "regression",
        "metric": "huber" if cfg.objective == "huber" else "l2",
        "seed": cfg.seed, "bagging_seed": cfg.seed, "feature_fraction_seed": cfg.seed,
        "data_random_seed": cfg.seed, "deterministic": True, "force_col_wise": True,
        "num_threads": cfg.num_threads, "device_type": "cpu", "verbosity": -1,
        "bagging_fraction": 1.0, "bagging_freq": 0, "feature_fraction": 1.0,
        "max_bin": 255, "feature_pre_filter": False,
    }
    if cfg.objective == "huber":
        p["alpha"] = float(cfg.huber_delta_sd * np.std(y_train_scaled))
    return p


def _seen_labels(xy: XY, cfg: TrainConfig, salt: int) -> np.ndarray:
    """Labels the model is allowed to see (unscaled). Under the shuffle control every label
    that reaches training, early stopping or dev tuning is permuted (independent
    permutations per role), so no true label information can reach the model."""
    if cfg.control == "shuffle":
        return np.random.default_rng([cfg.seed, salt]).permutation(xy.y)
    return xy.y


def _train_labels(train: XY, cfg: TrainConfig) -> np.ndarray:
    return _seen_labels(train, cfg, 0) * cfg.label_scale


def _score(m: dict) -> float:
    return m["ic"] if m["ic"] is not None else -np.inf


def fit_lgbm(train: XY, val: XY, cfg: TrainConfig, hp: dict) -> tuple[FrozenModel, dict]:
    """Fixed hyperparameters ``hp``; ``val`` is used only for early stopping."""
    ytr = _train_labels(train, cfg)
    base = _lgbm_base_params(cfg, ytr)
    ds_params = {k: base[k] for k in ("max_bin", "feature_pre_filter", "data_random_seed", "num_threads",
                                       "verbosity")}
    dtrain = lgb.Dataset(train.X, label=ytr, feature_name=list(train.features), params=ds_params,
                         free_raw_data=False)
    dval = lgb.Dataset(val.X, label=_seen_labels(val, cfg, 1) * cfg.label_scale, reference=dtrain, params=ds_params,
                       free_raw_data=False)
    params = {**base, **hp}
    booster = lgb.train(params, dtrain, num_boost_round=cfg.max_rounds, valid_sets=[dval], valid_names=["val"],
                        callbacks=[lgb.early_stopping(cfg.early_stopping_rounds, first_metric_only=True,
                                                      verbose=False)])
    it = int(booster.best_iteration) or booster.current_iteration()
    fm = FrozenModel("lgbm", tuple(train.features), params, cfg.label_scale,
                     booster_str=booster.model_to_string(num_iteration=it), best_iteration=it)
    return fm, {"best_iteration": it, "val_loss": float(booster.best_score["val"][base["metric"]]),
                "hit_max_rounds": it >= cfg.max_rounds}


def fit_ridge(train: XY, val: XY, cfg: TrainConfig, hp: dict) -> tuple[FrozenModel, dict]:
    """Fixed ``hp["alpha"]``; imputation, winsorisation and scaling fitted on ``train`` only.
    ``val`` is not used (kept for a uniform signature)."""
    ytr = _train_labels(train, cfg)
    X = train.X.astype(np.float64)
    med = np.nanmedian(X, axis=0)
    med = np.where(np.isfinite(med), med, 0.0)
    X = np.where(np.isnan(X), med, X)
    lo = np.quantile(X, cfg.winsor_q, axis=0)
    hi = np.quantile(X, 1.0 - cfg.winsor_q, axis=0)
    X = np.clip(X, lo, hi)
    mean = X.mean(axis=0)
    scale = X.std(axis=0)
    scale = np.where(scale > 0, scale, 1.0)
    r = Ridge(alpha=float(hp["alpha"]), solver="cholesky", fit_intercept=True).fit((X - mean) / scale, ytr)
    rd = {"median": med.tolist(), "lo": lo.tolist(), "hi": hi.tolist(), "mean": mean.tolist(),
          "scale": scale.tolist(), "coef": r.coef_.tolist(), "intercept": float(r.intercept_)}
    fm = FrozenModel("ridge", tuple(train.features), {"alpha": float(hp["alpha"]), "winsor_q": cfg.winsor_q,
                                                       "num_threads": cfg.num_threads}, cfg.label_scale, ridge=rd)
    return fm, {}


def fit_fold(train: XY, val: XY, cfg: TrainConfig, hp: dict) -> tuple[FrozenModel, dict]:
    """One model per fold with the globally fixed hyperparameters ``hp``."""
    if len(train) == 0 or len(val) == 0:
        raise ValueError(f"empty training ({len(train)}) or validation ({len(val)}) set")
    return (fit_lgbm if cfg.model == "lgbm" else fit_ridge)(train, val, cfg, hp)


def candidate_grid(cfg: TrainConfig) -> list[dict]:
    return [dict(g) for g in cfg.lgbm_grid] if cfg.model == "lgbm" else [{"alpha": a} for a in cfg.ridge_alphas]


def tune_on_dev(dev_splits: list[tuple[XY, XY]], cfg: TrainConfig, overlap_rows: int = 1) -> tuple[dict, list[dict]]:
    """Choose hyperparameters ONCE on the dev days (SPEC 7.1).

    ``dev_splits`` holds one (train, val) pair per training group (per symbol, or one
    pooled pair), all built from dev days only. Each candidate is scored by the mean
    validation Spearman IC across the pairs; ties keep the earlier grid point.
    """
    log, best = [], None
    for gi, hp in enumerate(candidate_grid(cfg)):
        per = []
        for tr, va in dev_splits:
            m, info = fit_fold(tr, va, cfg, hp)
            per.append({**info, "val": signal_metrics(m.predict(va.X), _seen_labels(va, cfg, 1), overlap_rows)})
        scores = [_score(p["val"]) for p in per]
        score = float(np.mean(scores))
        log.append({"grid_index": gi, "params": hp, "score_mean_val_ic": score if np.isfinite(score) else None,
                    "per_group": per})
        if best is None or score > best[0]:
            best = (score, gi, hp)
    for r in log:
        r["selected"] = r["grid_index"] == best[1]
    return best[2], log
