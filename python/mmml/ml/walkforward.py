"""Walk-forward driver (SPEC 7, 7.1).

1. Dev phase: hyperparameters are chosen ONCE on the dev days d_1..d_4 (train d_1..d_3,
   validate d_4; mean validation IC over the training groups), or loaded from
   ``--hparams FILE``. Dev days are never test days.
2. Per fold i >= 5: train d_1..d_{i-2} with the fixed hyperparameters, early-stop on
   d_{i-1}, freeze. The same frozen model writes the validation-day ``.sig`` (for alpha
   tuning in mmsim) and, after a line is appended to ``results/test_ledger.jsonl``, reads
   the test day d_i once to write its ``.sig`` and out-of-sample metrics. No refit.

A run whose folds all evaluate dev days (``--min-test-index 4`` on d_1..d_4) is a dev run: it
goes to ``results/dev_ledger.jsonl`` and ignores the pre-registration. Dev days and test days
cannot be mixed in one run.

CLI::

    $env:PYTHONPATH="python"
    .venv\\Scripts\\python -m mmml.ml.walkforward --symbols BTCUSDT ETHUSDT --horizon 1s \\
        --model lgbm --exp-id m7_lgbm_1s_full

Outputs ``results/runs/<UTC stamp>_<exp-id>/``: config.json (incl. prereg hash), git.json,
inputs.json (SPEC 9 hashes), dev_tuning.json, folds/<SYM>_<test>.json,
models/<group>_<test>.(txt|json), sig/<SYM>/fold_<test>/<SYM>_<val>.val.sig and
<SYM>_<test>.test.sig, metrics.json. ``.sig`` timestamps are the unshifted feature ts;
mmsim applies the model latency. The backtest (mmsim AS vs AS+ML) is a separate step.
"""

from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path

import numpy as np

import mmml
from mmml.data.evt import write_sig
from mmml.prereg import load_prereg

from .featio import FeatureDay, discover_dates, feature_path, load_day
from .labels import day_labels, horizon_name, parse_horizon, tradable_return
from .metrics import signal_metrics
from .predict import predict_day
from .rundir import (DEFAULT_DEV_LEDGER, DEFAULT_LEDGER, DEFAULT_PREREG, DEFAULT_RUNS_DIR, REPO_ROOT, file_hash, git_info, make_run_dir,
                     prereg_info, write_json)
from .splits import DevLedger, TestLedger, dev_days, is_dev_day, walk_forward_folds
from .train import XY, TrainConfig, concat_xy, day_xy, fit_fold, tune_on_dev

DEFAULT_FEATURE_DIR = REPO_ROOT / "data" / "features"


class _DayCache:
    """Loads days and their labelled XY lazily, and records which days were touched so the
    driver can assert that a test day is never read before its ledger line."""

    def __init__(self, feature_dir: Path, horizon_us: int, features: tuple[str, ...]):
        self.feature_dir, self.horizon_us, self.features = Path(feature_dir), horizon_us, features
        self.days: dict[tuple[str, int], FeatureDay] = {}
        self.xy: dict[tuple[str, int], XY] = {}

    def touched(self, symbol: str, date: int) -> bool:
        return (symbol, date) in self.days

    def day(self, symbol: str, date: int) -> FeatureDay:
        k = (symbol, date)
        if k not in self.days:
            self.days[k] = load_day(feature_path(self.feature_dir, symbol, date))
        return self.days[k]

    def get_xy(self, symbol: str, date: int) -> XY:
        k = (symbol, date)
        if k not in self.xy:
            self.xy[k] = day_xy(self.day(symbol, date), self.horizon_us, self.features)
        return self.xy[k]


def _summary(fold_metrics: list[dict]) -> dict:
    def mean(key):
        v = [m.get(key) for m in fold_metrics if m.get(key) is not None]
        return float(np.mean(v)) if v else None

    ics = [m["ic"] for m in fold_metrics if m["ic"] is not None]
    sd = float(np.std(ics, ddof=1)) if len(ics) > 1 else 0.0
    return {"n_folds": len(fold_metrics), "mean_ic": mean("ic"), "mean_ic_tradable": mean("ic_tradable"),
            "mean_r2_oos": mean("r2_oos"), "mean_hit_rate": mean("hit_rate"), "mean_pearson": mean("pearson"),
            "ic_t_across_folds": float(np.mean(ics) / (sd / np.sqrt(len(ics)))) if sd > 0 else None,
            "n_folds_ic_positive": int(sum(i > 0 for i in ics))}


def run_walkforward(symbols: list[str], horizon: str, cfg: TrainConfig, exp_id: str, feature_dir: Path,
                    runs_dir: Path = DEFAULT_RUNS_DIR, ledger_path: Path | None = None, pool: bool = False,
                    min_test_index: int = 5, hparams: dict | None = None, rerun_reason: str | None = None,
                    tradable_latency_us: int | None = None, prereg_path: Path | None = DEFAULT_PREREG,
                    log=print) -> Path:
    horizon_us = parse_horizon(horizon)
    feature_dir = Path(feature_dir)
    dates = {s: discover_dates(feature_dir, s) for s in symbols}
    for s, ds in dates.items():
        if len(ds) <= min_test_index - 1:
            raise SystemExit(f"{s}: {len(ds)} feature days in {feature_dir}, need >= {min_test_index}")
    if pool and len({tuple(d) for d in dates.values()}) != 1:
        raise SystemExit("--pool needs the same dates for every symbol")
    overlap_rows = None  # h / grid, set from the first loaded day

    evaluated = [is_dev_day(s, f.test_date) for s in symbols for f in walk_forward_folds(dates[s], min_test_index)]
    dev_run = all(evaluated)
    if any(evaluated) and not dev_run:
        raise SystemExit("the folds evaluate both dev days and test days; run them separately (SPEC 7.1)")
    ledger_path = Path(ledger_path or (DEFAULT_DEV_LEDGER if dev_run else DEFAULT_LEDGER))
    if dev_run and ledger_path.resolve() == DEFAULT_LEDGER.resolve():
        raise SystemExit(f"a run on dev days does not go into the test ledger {ledger_path} (SPEC 7.1)")
    if not dev_run and ledger_path.resolve() == DEFAULT_DEV_LEDGER.resolve():
        raise SystemExit(f"a run on test days does not go into the dev ledger {ledger_path} (SPEC 7.1)")
    prereg = None if dev_run else prereg_info(prereg_path)
    prereg_sha = prereg["sha256"] if prereg else None
    if prereg:
        load_prereg(prereg_path)
    elif not dev_run and ledger_path.resolve() == DEFAULT_LEDGER.resolve():
        raise SystemExit(f"the test days need a frozen pre-registration ({prereg_path} not found, SPEC 7.1); "
                         f"for synthetic days pass another --ledger")
    ledger = DevLedger(ledger_path) if dev_run else TestLedger(ledger_path)
    # Fail fast, before any work or run dir, if a planned test day was already used.
    # The check inside ``ledger.record`` (under a lock) remains the actual guard.
    for s in symbols:
        for f in walk_forward_folds(dates[s], min_test_index):
            ledger.check(exp_id, s, f.test_date, "signal", rerun_reason, prereg_sha)

    git = git_info()
    run_dir = make_run_dir(runs_dir, exp_id)
    run_id = run_dir.name
    config = {"exp_id": exp_id, "run_id": run_id, "symbols": symbols, "pool": pool, "horizon": horizon_name(horizon_us),
              "horizon_us": horizon_us, "min_test_index": min_test_index,
              "dev_days": {s: list(dev_days(dates[s], min_test_index)) for s in symbols},
              "feature_dir": str(feature_dir), "ledger": str(Path(ledger_path)), "train": cfg.to_dict(),
              "hparams_given": hparams, "rerun_reason": rerun_reason, "tradable_latency_us": tradable_latency_us,
              "prereg": prereg, "mmml_version": mmml.__version__, "command": sys.argv,
              "signal_timestamp": "feature ts_us, unshifted; mmsim adds model latency"}
    write_json(run_dir / "config.json", config)
    write_json(run_dir / "git.json", git)
    inputs = {}
    for s in symbols:
        for d in dates[s]:
            p = feature_path(feature_dir, s, d)
            inputs[p.name] = file_hash(p)
            inputs[p.with_suffix(".json").name] = file_hash(p.with_suffix(".json"))
    write_json(run_dir / "inputs.json", inputs)
    log(f"run {run_id}: {len(inputs) // 2} feature files")

    groups = [list(symbols)] if pool else [[s] for s in symbols]
    caches = {tuple(g): _DayCache(feature_dir, horizon_us, cfg.features) for g in groups}

    # ---- 1. dev phase: global hyperparameters on dev days only
    first = caches[tuple(groups[0])].day(groups[0][0], dates[groups[0][0]][0])
    overlap_rows = max(1, horizon_us // first.grid_us)
    if hparams is None:
        splits = []
        for g in groups:
            dd = dev_days(dates[g[0]], min_test_index)
            c = caches[tuple(g)]
            splits.append((concat_xy([c.get_xy(s, d) for s in g for d in dd[:-1]], stride=cfg.train_stride),
                           concat_xy([c.get_xy(s, dd[-1]) for s in g])))
        hp, tune_log = tune_on_dev(splits, cfg, overlap_rows)
        source = "tuned on dev days"
    else:
        hp, tune_log, source = dict(hparams), [], "given (--hparams)"
    write_json(run_dir / "dev_tuning.json", {"hparams": hp, "source": source, "log": tune_log})
    log(f"hyperparameters ({source}): {hp}")

    # ---- 2. walk-forward folds
    per_symbol: dict[str, list[dict]] = {s: [] for s in symbols}
    cat: dict[str, dict[str, list]] = {s: {"p": [], "y": [], "yt": []} for s in symbols}
    versions = set()
    for group in groups:
        cache = caches[tuple(group)]
        gname = "POOLED" if pool else group[0]
        for fold in walk_forward_folds(dates[group[0]], min_test_index):
            assert all(not cache.touched(s, fold.test_date) for s in group), "test day read before its fold"
            train = concat_xy([cache.get_xy(s, d) for s in group for d in fold.train_dates], stride=cfg.train_stride)
            val = concat_xy([cache.get_xy(s, fold.val_date) for s in group])
            assert train.date.max() < fold.val_date and np.all(val.date == fold.val_date)
            assert np.all(train.target_ts_us - train.ts_us == horizon_us)
            model, fit_info = fit_fold(train, val, cfg, hp)
            fp = model.fingerprint()
            mpath = run_dir / "models" / f"{gname}_{fold.test_date}.{'txt' if model.kind == 'lgbm' else 'json'}"
            mpath.parent.mkdir(parents=True, exist_ok=True)
            mpath.write_text(model.serialize())
            for s in group:
                sig_dir = run_dir / "sig" / s / f"fold_{fold.test_date}"
                # validation day: same frozen model (alpha is tuned on these predictions)
                vday, vxy = cache.day(s, fold.val_date), cache.get_xy(s, fold.val_date)
                vrows, vts, vpred = predict_day(vday, model)
                vsp = sig_dir / f"{s}_{fold.val_date}.val.sig"
                write_sig(vsp, vts, vpred, vday.date, s)
                vpos = np.searchsorted(vrows, np.searchsorted(vday.ts_us, vxy.ts_us))
                val_m = signal_metrics(vpred[vpos].astype(np.float64), vxy.y, overlap_rows)
                # ---- frozen: log the test-day use, then touch the test day once
                ledger.record(exp_id, s, fold.test_date, stage="signal", git_commit=git["commit"],
                              prereg_sha256=prereg_sha, run_id=run_id,
                              rerun_reason=rerun_reason, model_sha256=fp)
                tday = cache.day(s, fold.test_date)
                versions.add(tday.meta["featdump_version"])
                trows, tts, tpred = predict_day(tday, model)
                tsp = sig_dir / f"{s}_{fold.test_date}.test.sig"
                write_sig(tsp, tts, tpred, tday.date, s)
                txy = cache.get_xy(s, fold.test_date)
                lab_rows = np.searchsorted(tday.ts_us, txy.ts_us)
                pos = np.searchsorted(trows, lab_rows)
                assert np.array_equal(trows[pos], lab_rows), "labelled rows must be a subset of signal rows"
                p_lab = tpred[pos].astype(np.float64)
                yt = None
                if tradable_latency_us is not None:
                    yt = tradable_return(tday, day_labels(tday, horizon_us), tradable_latency_us)
                test_m = signal_metrics(p_lab, txy.y, overlap_rows, yt)
                cat[s]["p"].append(p_lab)
                cat[s]["y"].append(txy.y)
                if yt is not None:
                    cat[s]["yt"].append(yt)
                rec = {"run_id": run_id, "exp_id": exp_id, "symbol": s, "group": gname, "test_index": fold.test_index,
                       "train_dates": list(fold.train_dates), "val_date": fold.val_date, "test_date": fold.test_date,
                       "n_train": len(train), "n_val": len(val), "hparams": hp, "fit": fit_info,
                       "model_sha256": fp, "model_path": str(mpath), "params": model.params,
                       "val_metrics": val_m, "test_metrics": test_m,
                       "sig": {"val": {**file_hash(vsp), "n": len(vrows)}, "test": {**file_hash(tsp), "n": len(trows)}}}
                write_json(run_dir / "folds" / f"{s}_{fold.test_date}.json", rec)
                per_symbol[s].append({"test_date": fold.test_date, **test_m})
                log(f"  {s} test {fold.test_date}: IC={test_m['ic']:.4f} (HAC se {test_m['ic_se_hac']:.4f}) "
                    f"R2oos={test_m['r2_oos']:.4f} hit={test_m['hit_rate']:.4f} n={test_m['n']}"
                    if test_m["ic"] is not None else f"  {s} test {fold.test_date}: IC undefined (constant)")
        del cache
        caches.pop(tuple(group))

    metrics = {"run_id": run_id, "exp_id": exp_id, "horizon": horizon_name(horizon_us), "model": cfg.model,
               "objective": cfg.objective, "feature_set": cfg.feature_set, "pool": pool, "control": cfg.control,
               "hparams": hp, "hparams_source": source, "overlap_rows": overlap_rows,
               "featdump_versions": sorted(versions), "per_fold": per_symbol,
               "summary": {s: _summary(per_symbol[s]) for s in symbols},
               "concatenated_test": {s: signal_metrics(np.concatenate(cat[s]["p"]), np.concatenate(cat[s]["y"]),
                                                       overlap_rows,
                                                       np.concatenate(cat[s]["yt"]) if cat[s]["yt"] else None)
                                     for s in symbols}}
    write_json(run_dir / "metrics.json", metrics)
    log(f"done: {run_dir}")
    return run_dir


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(prog="python -m mmml.ml.walkforward", description="M7 walk-forward (SPEC 7)")
    ap.add_argument("--symbols", nargs="+", required=True)
    ap.add_argument("--horizon", default="1s")
    ap.add_argument("--model", choices=["lgbm", "ridge"], default="lgbm")
    ap.add_argument("--objective", choices=["l2", "huber"], default="l2")
    ap.add_argument("--features", choices=["full", "obi"], default="full")
    ap.add_argument("--pool", action="store_true", help="pool training across symbols (ablation)")
    ap.add_argument("--exp-id", required=True)
    ap.add_argument("--feature-dir", type=Path, default=DEFAULT_FEATURE_DIR)
    ap.add_argument("--runs-dir", type=Path, default=DEFAULT_RUNS_DIR)
    ap.add_argument("--ledger", type=Path,
                    help="default: results/dev_ledger.jsonl if every fold evaluates a dev day, else results/test_ledger.jsonl")
    ap.add_argument("--prereg", type=Path, default=DEFAULT_PREREG)
    ap.add_argument("--hparams", type=Path, help="JSON file with fixed hyperparameters (skips dev tuning)")
    ap.add_argument("--rerun-reason", help="allow re-evaluating already-used test days; logged in the ledger")
    ap.add_argument("--tradable-latency", help="also report IC vs the return from T+latency to T+h (e.g. 1ms)")
    ap.add_argument("--seed", type=int, default=42)
    ap.add_argument("--num-threads", type=int, default=8)
    ap.add_argument("--max-rounds", type=int, default=2000)
    ap.add_argument("--early-stopping", type=int, default=100)
    ap.add_argument("--train-stride", type=int, default=1)
    ap.add_argument("--min-test-index", type=int, default=5)
    ap.add_argument("--control", choices=["none", "shuffle"], default="none",
                    help="shuffle = permute training labels (negative control)")
    a = ap.parse_args(argv)
    cfg = TrainConfig(model=a.model, objective=a.objective, feature_set=a.features, seed=a.seed,
                      num_threads=a.num_threads, max_rounds=a.max_rounds, early_stopping_rounds=a.early_stopping,
                      train_stride=a.train_stride, control=a.control)
    hp = json.loads(a.hparams.read_text()) if a.hparams else None
    lat = parse_horizon(a.tradable_latency) if a.tradable_latency else None
    run_walkforward(a.symbols, a.horizon, cfg, a.exp_id, a.feature_dir, a.runs_dir, a.ledger, a.pool,
                    a.min_test_index, hp, a.rerun_reason, lat, a.prereg)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
