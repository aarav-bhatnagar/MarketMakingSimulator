"""Write model predictions as a ``.sig`` stream (SPEC 3.2).

One record per feature row with ``valid == 1``, ``ts_us >= warmup_end_ts_us`` and ``ts_us``
not strictly inside a reconnect gap ``(start_us, end_us)`` (featdump should not sample
there anyway; this is a defensive filter). The
record timestamp is the feature snapshot time ``ts_us`` itself, *not shifted*: the model
latency is applied by ``mmsim``, which makes ``value`` visible at
``ts_us + model_latency_us``. Do not add the latency here, or it would be applied twice.

``value`` is the predicted forward mid log-return over the training horizon (float32).
"""

from __future__ import annotations

from pathlib import Path

import numpy as np

from mmml.data.evt import write_sig

from .featio import FeatureDay
from .train import FrozenModel


def signal_rows(day: FeatureDay) -> np.ndarray:
    ts = day.ts_us
    keep = (day.col("valid") != 0) & (ts >= day.warmup_end_ts_us)
    for s, e in day.gaps:
        keep &= ~((ts > s) & (ts < e))
    return np.flatnonzero(keep).astype(np.int64)


def predict_day(day: FeatureDay, model: FrozenModel) -> tuple[np.ndarray, np.ndarray, np.ndarray]:
    """(rows, ts_us, float32 predictions) for every signal row of the day."""
    rows = signal_rows(day)
    pred = model.predict(day.matrix(model.features, rows)).astype(np.float32)
    return rows, day.ts_us[rows], pred


def write_day_signal(path: Path, day: FeatureDay, model: FrozenModel) -> tuple[np.ndarray, np.ndarray]:
    rows, ts, pred = predict_day(day, model)
    write_sig(Path(path), ts, pred, day.date, day.symbol)
    return rows, pred
