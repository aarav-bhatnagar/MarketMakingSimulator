"""Out-of-sample signal metrics: Spearman IC (with overlap-robust standard errors), R^2
and hit rate."""

from __future__ import annotations

import math

import numpy as np
from scipy.stats import pearsonr, rankdata, spearmanr


def _f(x) -> float | None:
    return None if x is None or not math.isfinite(x) else float(x)


def ic_standard_errors(pred: np.ndarray, y: np.ndarray, overlap_rows: int, n_blocks: int = 20) -> dict:
    """Overlap-robust standard errors for the Spearman IC (A1-N1).

    The Spearman IC equals the mean of ``z_t = u_t * v_t``, where u and v are the
    standardised ranks of pred and y. With 100 ms sampling and an h-second label,
    consecutive z_t share ``overlap_rows = h / grid`` label steps, so the i.i.d. SE is too
    small by roughly sqrt(overlap_rows).

    * ``ic_se_hac``: Newey-West (Bartlett kernel) SE of mean(z) with lag
      L = max(2 * overlap_rows, floor(4 (n/100)^(2/9))). Twice the overlap length covers
      the MA(overlap-1) structure induced by the label plus some feature persistence.
    * ``ic_se_block``: batch-means SE from ``n_blocks`` contiguous, equal-size blocks of
      rows (in time order): std(block means of z) / sqrt(n_blocks).
    Rows are taken in time order; dropped rows are ignored (small approximation).
    """
    n = len(y)
    out = {"ic_se_iid": None, "ic_se_hac": None, "ic_hac_lag": None, "ic_se_block": None, "ic_n_blocks": None}
    if n < 3:
        return out
    u, v = rankdata(pred), rankdata(y)
    su, sv = u.std(), v.std()
    if su == 0 or sv == 0:
        return out
    z = ((u - u.mean()) / su) * ((v - v.mean()) / sv)
    zc = z - z.mean()
    lag = int(min(n - 1, max(2 * overlap_rows, math.floor(4 * (n / 100) ** (2 / 9)))))
    lrv = float(zc @ zc) / n
    g0 = lrv
    for k in range(1, lag + 1):
        lrv += 2.0 * (1.0 - k / (lag + 1)) * float(zc[k:] @ zc[:-k]) / n
    out["ic_se_iid"] = _f(math.sqrt(g0 / n))
    out["ic_se_hac"] = _f(math.sqrt(max(lrv, 0.0) / n))
    out["ic_hac_lag"] = lag
    nb = min(n_blocks, n // max(2 * overlap_rows, 1))
    if nb >= 2:
        means = np.array([b.mean() for b in np.array_split(z, nb)])
        out["ic_se_block"] = _f(means.std(ddof=1) / math.sqrt(nb))
        out["ic_n_blocks"] = int(nb)
    return out


def signal_metrics(pred: np.ndarray, y: np.ndarray, overlap_rows: int = 1, y_tradable: np.ndarray | None = None
                   ) -> dict:
    """Metrics of a return forecast ``pred`` against realised forward returns ``y``.

    * ``ic``: Spearman rank correlation (None when either side is constant), with
      ``ic_se_hac`` / ``ic_se_block`` (see ``ic_standard_errors``) and ``ic_t_hac``.
    * ``pearson``: Pearson correlation.
    * ``r2_oos``: 1 - SSE / sum(y^2), i.e. against the zero forecast (no in-sample mean
      is used, so it is a true out-of-sample R^2; can be negative).
    * ``r2``: 1 - SSE / sum((y - mean(y))^2), the sklearn convention (uses the day's own
      mean as the benchmark; reported for reference only).
    * ``hit_rate``: share of sign(pred) == sign(y) over rows with y != 0 and pred != 0
      (mid returns are exactly zero on many rows, which would otherwise dominate).
    * ``ic_tradable``: Spearman IC against ``y_tradable`` (return from T+latency to T+h),
      over rows where it is finite; only when ``y_tradable`` is given.
    """
    pred = np.asarray(pred, dtype=np.float64)
    y = np.asarray(y, dtype=np.float64)
    n = len(y)
    out = {"n": int(n), "frac_y_zero": None, "ic": None, "ic_t_hac": None, "pearson": None, "r2_oos": None,
           "r2": None, "hit_rate": None, "n_hit": 0, "pred_mean": None, "pred_std": None, "y_std": None}
    out.update(ic_standard_errors(pred, y, overlap_rows))
    if n == 0:
        return out
    sse = float(np.sum((y - pred) ** 2))
    sy2 = float(np.sum(y**2))
    syc = float(np.sum((y - y.mean()) ** 2))
    const = np.ptp(pred) == 0 or np.ptp(y) == 0
    nz = (y != 0) & (pred != 0)
    ic = None if const else _f(spearmanr(pred, y).statistic)
    out.update(
        frac_y_zero=float(np.mean(y == 0)),
        ic=ic,
        ic_t_hac=_f(ic / out["ic_se_hac"]) if ic is not None and out["ic_se_hac"] else None,
        pearson=None if const else _f(pearsonr(pred, y).statistic),
        r2_oos=_f(1.0 - sse / sy2) if sy2 > 0 else None,
        r2=_f(1.0 - sse / syc) if syc > 0 else None,
        hit_rate=_f(float(np.mean(np.sign(pred[nz]) == np.sign(y[nz])))) if nz.any() else None,
        n_hit=int(nz.sum()),
        pred_mean=float(pred.mean()), pred_std=float(pred.std()), y_std=float(y.std()),
    )
    if y_tradable is not None:
        yt = np.asarray(y_tradable, dtype=np.float64)
        ok = np.isfinite(yt)
        c = ok.sum() < 3 or np.ptp(pred[ok]) == 0 or np.ptp(yt[ok]) == 0
        out["ic_tradable"] = None if c else _f(spearmanr(pred[ok], yt[ok]).statistic)
        out["n_tradable"] = int(ok.sum())
    return out
