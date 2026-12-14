"""Multiplicity adjustment for the ablation family (Holm 1979)."""

from __future__ import annotations

import numpy as np


def holm(p_values, alpha: float = 0.05) -> tuple[np.ndarray, np.ndarray]:
    """Holm step-down adjusted p-values and rejections (FWER ≤ alpha, any dependence).

    ``p_adj[(i)] = max_{j ≤ i} min(1, (m − j) · p_(j))`` over the ascending order (0-based j).
    Returns ``(p_adjusted, reject)`` in the input order.
    """
    p = np.asarray(p_values, dtype=np.float64).ravel()
    if np.any((p < 0) | (p > 1) | ~np.isfinite(p)):
        raise ValueError("p-values must be in [0, 1]")
    m = p.size
    order = np.argsort(p, kind="stable")
    adj_sorted = np.minimum(1.0, np.maximum.accumulate((m - np.arange(m)) * p[order]))
    adj = np.empty(m)
    adj[order] = adj_sorted
    return adj, adj <= alpha
