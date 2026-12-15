"""Independent check of the signal's IC on one development day.

Recomputes obi_1 and the forward label from the raw .evt events at randomly drawn grid times T
and compares them with the pipeline's feature file. The stream is cut at every T: the book at T
is read before any event with local_ts > T is applied, and the label's end price comes from the
book cut at T + h. The book here is a plain "last quantity per price" array, written for this
check; it shares no code with the C++ engine or with mmml.features_ref. The file is read in
chunks (memory stays in the hundreds of MB).

    PYTHONPATH=python python scripts/check_signal_validity.py --symbol BTCUSDT --date 20250301 \
        --data-dir data/bin --feature-dir data/features_dev --ml-run results/dev_runs/<run> \
        --runs-dir results/dev_runs

Writes <runs-dir>/<stamp>_signal-validity_<SYM>_<date>/ with config, git, inputs and metrics.json.
Dev days only.
"""

from __future__ import annotations

import argparse
import sys
import time
from pathlib import Path

import numpy as np

from mmml.data.evt import (EVENT_DTYPE, EVT_HEADER, FLAG_SNAPSHOT, SIDE_BID, TYPE_BOOK, read_evt_header)
from mmml.ml.featio import feature_path, load_day
from mmml.ml.labels import day_labels, parse_horizon
from mmml.ml.metrics import signal_metrics
from mmml.ml.rundir import file_hash, git_info, make_run_dir, write_json
from mmml.ml.sigio import read_sig_any
from mmml.ml.splits import is_dev_day

CHUNK = 1 << 21  # events (64 MB)


class Side:
    """Last quantity per price. ``hint`` is never worse than the best price (sign: +1 bids, -1 asks)."""

    def __init__(self, sign: int):
        self.sign, self.qty, self.hint = sign, np.zeros(1 << 21, np.int64), None

    def clear(self) -> None:
        self.qty[:] = 0
        self.hint = None

    def apply(self, px: np.ndarray, qty: np.ndarray) -> None:
        if not len(px):
            return
        if px.min() < 0:
            raise ValueError("negative price")
        if px.max() >= len(self.qty):
            self.qty = np.concatenate([self.qty, np.zeros(int(px.max()) + 1024 - len(self.qty), np.int64)])
        self.qty[px] = qty  # for a repeated price NumPy keeps the last value, which is the latest event
        live = px[qty > 0]
        if len(live):
            p = int(live.max() if self.sign > 0 else live.min())
            self.hint = p if self.hint is None or (p - self.hint) * self.sign > 0 else self.hint

    def best(self) -> tuple[int, int]:
        """(price, quantity) of the best level, or (-1, 0)."""
        p, n = self.hint, 256
        while p is not None and 0 <= p < len(self.qty):
            w = self.qty[max(0, p - n + 1):p + 1][::-1] if self.sign > 0 else self.qty[p:p + n]
            k = int(np.argmax(w > 0))
            if w[k] > 0:
                self.hint = p - self.sign * k
                return self.hint, int(self.qty[self.hint])
            p, n = p - self.sign * len(w), n * 4
        self.hint = None
        return -1, 0


def chunks_of(path: Path, chunk: int = CHUNK):
    n = read_evt_header(path).n_events
    with open(path, "rb") as f:
        f.seek(EVT_HEADER.size)
        while n > 0:
            ev = np.fromfile(f, EVENT_DTYPE, min(chunk, n))
            if not len(ev):
                raise ValueError(f"{path}: truncated")
            n -= len(ev)
            yield ev


def top_of_book_at(chunks, cuts: np.ndarray) -> np.ndarray:
    """(bid px, bid qty, ask px, ask qty) at every cut (sorted, unique): the state after all
    events with local_ts <= cut, taken before any later event is applied."""
    cuts = np.asarray(cuts, np.int64)
    if np.any(np.diff(cuts) <= 0):
        raise ValueError("cuts must be strictly increasing")
    bid, ask, in_snapshot = Side(1), Side(-1), False
    out, i, last_ts = np.zeros((len(cuts), 4), np.int64), 0, -1

    def apply(ev: np.ndarray) -> None:
        nonlocal in_snapshot
        ev = ev[ev["type"] == TYPE_BOOK]
        if not len(ev):
            return
        snap = (ev["flags"] & FLAG_SNAPSHOT) != 0
        starts = np.flatnonzero(snap & ~np.concatenate([[in_snapshot], snap[:-1]]))
        in_snapshot = bool(snap[-1])
        if len(starts):  # everything before the last block start is wiped by it
            bid.clear()
            ask.clear()
            ev = ev[starts[-1]:]
        b = ev["side"] == SIDE_BID
        bid.apply(ev["price_ticks"][b], ev["qty_lots"][b])
        ask.apply(ev["price_ticks"][~b], ev["qty_lots"][~b])

    for ev in chunks:
        ts = ev["local_ts_us"]
        if ts[0] < last_ts or np.any(np.diff(ts) < 0):
            raise ValueError("local_ts must not decrease")
        last_ts, pos = int(ts[-1]), 0
        ends = np.searchsorted(ts, cuts[i:], side="right")
        for end in ends[ends < len(ev)]:
            apply(ev[pos:end])
            out[i] = (*bid.best(), *ask.best())
            pos, i = int(end), i + 1
        apply(ev[pos:])
        if i == len(cuts):
            return out
    for k in range(i, len(cuts)):  # the stream ended
        out[k] = (*bid.best(), *ask.best())
    return out


def recompute(chunks, t: np.ndarray, horizon_us: int, delay_us: int) -> dict[str, np.ndarray]:
    """obi_1 at T, log mid(T+h)/mid(T) and log mid(T+h)/mid(T+delay). NaN without a valid book."""
    cuts = np.unique(np.concatenate([t, t + delay_us, t + horizon_us]))
    top = top_of_book_at(chunks, cuts)

    def at(x):
        b, qb, a, qa = top[np.searchsorted(cuts, x)].T
        ok = (b >= 0) & (a >= 0) & (b < a)
        mid = np.where(ok, (a + b) * 0.5, np.nan)
        return mid, np.where(ok, (qb - qa) / np.maximum(qb + qa, 1), np.nan)

    m0, obi = at(t)
    md, m1 = at(t + delay_us)[0], at(t + horizon_us)[0]
    return {"obi_1": obi, "label": np.log(m1 / m0), "label_delayed": np.log(m1 / md)}


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--symbol", default="BTCUSDT")
    ap.add_argument("--date", type=int, default=20250301)
    ap.add_argument("--horizon", default="1s")
    ap.add_argument("--delay", default="6ms", help="also use a label that starts at T + delay")
    ap.add_argument("--n", type=int, default=20_000)
    ap.add_argument("--seed", type=int, default=7)
    ap.add_argument("--data-dir", type=Path, required=True)
    ap.add_argument("--feature-dir", type=Path, required=True)
    ap.add_argument("--ml-run", type=Path, required=True, help="dev run whose frozen predictions are scored")
    ap.add_argument("--runs-dir", type=Path, required=True)
    a = ap.parse_args(argv)
    if not is_dev_day(a.symbol, a.date):
        raise SystemExit(f"{a.symbol} {a.date} is not a dev day (SPEC 7.1)")
    evt, t0 = a.data_dir / f"{a.symbol}_{a.date}.evt", time.time()
    h = read_evt_header(evt)
    day = load_day(feature_path(a.feature_dir, a.symbol, a.date))
    if {(h.symbol, h.date), (day.symbol, day.date)} != {(a.symbol, a.date)}:
        raise SystemExit("file header does not match --symbol/--date")
    hz, delay = parse_horizon(a.horizon), parse_horizon(a.delay)

    lab = day_labels(day, hz)
    ts = day.ts_us
    p_label = np.full(len(ts), np.nan)
    p_label[lab.rows] = lab.y
    # Any grid time after the warm-up may be drawn, whether or not the pipeline has a label there.
    pool = np.flatnonzero((ts >= day.warmup_end_ts_us) & (ts + hz <= ts[-1]))
    rows = np.sort(np.random.default_rng(a.seed).choice(pool, a.n, replace=False))
    r = recompute(chunks_of(evt), ts[rows], hz, delay)

    sig_path = a.ml_run / "sig" / a.symbol / f"fold_{a.date}" / f"{a.symbol}_{a.date}.test.sig"
    _, sig = read_sig_any(sig_path)
    pred = np.full(len(ts), np.nan)
    pred[np.searchsorted(ts, sig["ts_us"])] = sig["value"]

    p_obi, overlap = np.asarray(day.col("obi_1")), hz // day.grid_us

    def diff(mine, theirs):
        both = np.isfinite(mine) & np.isfinite(theirs)
        d = np.abs(mine[both] - theirs[both])
        return {"n_compared": int(both.sum()), "n_only_one_finite": int((np.isfinite(mine) != np.isfinite(theirs)).sum()),
                "max_abs_diff": float(d.max()), "n_diff_above_1e-12": int((d > 1e-12).sum())}

    def ic(x, y, ov=1):
        ok = np.isfinite(x) & np.isfinite(y)
        m = signal_metrics(x[ok], y[ok], ov)
        return {"n": m["n"], "ic": m["ic"], "ic_se_hac": m["ic_se_hac"]}

    metrics = {
        "obi_1": diff(r["obi_1"], p_obi[rows]), "label": diff(r["label"], p_label[rows]),
        "ic_full_day": {"obi_1_pipeline": ic(p_obi, p_label, overlap), "model_pipeline": ic(pred, p_label, overlap)},
        "ic_sample": {"obi_1_pipeline": ic(p_obi[rows], p_label[rows]), "obi_1_recomputed": ic(r["obi_1"], r["label"]),
                      "model_on_pipeline_label": ic(pred[rows], p_label[rows]),
                      "model_on_recomputed_label": ic(pred[rows], r["label"]),
                      "obi_1_recomputed_delayed_label": ic(r["obi_1"], r["label_delayed"]),
                      "model_on_recomputed_delayed_label": ic(pred[rows], r["label_delayed"])},
        "wall_s": round(time.time() - t0, 1)}
    d = make_run_dir(a.runs_dir, f"signal-validity_{a.symbol}_{a.date}")
    write_json(d / "config.json", {**vars(a), "command": sys.argv, "horizon_us": hz, "delay_us": delay,
                                   "ml_run": a.ml_run.name})
    write_json(d / "git.json", git_info())
    write_json(d / "inputs.json", {p.name: file_hash(p) for p in (evt, day.path, day.path.with_suffix(".json"), sig_path)})
    write_json(d / "metrics.json", metrics)
    for k in ("obi_1", "label"):
        print(k, metrics[k])
    for g in ("ic_full_day", "ic_sample"):
        for k, v in metrics[g].items():
            print(f"{g:12s} {k:36s} IC {v['ic']:.4f} (HAC se {v['ic_se_hac']:.4f}, n {v['n']})")
    print(f"run {d.name}, {metrics['wall_s']} s")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
