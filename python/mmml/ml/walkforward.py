"""Walk-forward driver (SPEC 7, 7.1).

1. Dev phase: hyperparameters are chosen ONCE on the dev days d_1..d_4 (train d_1..d_3,
   validate d_4; mean validation IC over the training groups), or loaded from
   ``--hparams FILE``. Dev days are never test days.
2. Per fold i >= 5: train d_1..d_{i-2} with the fixed hyperparameters, early-stop on
   d_{i-1}, freeze. The same frozen model writes the validation-day ``.sig`` (for alpha
   tuning in mmsim) and, after a line is appended to ``results/test_ledger.jsonl``, reads
   the test day d_i once to write its ``.sig``. No refit.
3. Metrics are computed from the stored ``.sig`` files (``score_run``). For a test day they are
   withheld until the ledger holds finished test runs of both primary arms (AS and AS+ML), and
   for an ablation of its own AS+ML arm, on that day, so no IC can influence a selection. ``--score RUN_DIR`` adds them afterwards.

There are three kinds of run, which cannot be mixed:

* dev: every fold evaluates a dev day (``--min-test-index 4`` on d_1..d_4). It goes to
  ``results/dev_ledger.jsonl`` and ignores the pre-registration.
* test: any other day of a real symbol. The ledger must be the official one, the model
  configuration must equal the pre-registration's (``--ablation NAME`` for a listed ablation),
  the days must be exactly the registered ones, and the experiment ID is a hash of the model
  configuration (``mmml.prereg.model_exp_id``), so ``--exp-id`` is not needed.
* synthetic: symbols that start with ``SYN`` (generated files, for tests), with their own ledger.

CLI::

    $env:PYTHONPATH="python"
    .venv\\Scripts\\python -m mmml.ml.walkforward --symbols BTCUSDT ETHUSDT --ablation primary
    .venv\\Scripts\\python -m mmml.ml.walkforward --score results/runs/<run>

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
from mmml.prereg import load_prereg, model_exp_id, model_spec, spec_differences

from .featio import FeatureDay, discover_dates, feature_path, load_day
from .labels import day_labels, horizon_name, parse_horizon, tradable_return
from .metrics import signal_metrics
from .predict import predict_day
from .sigio import read_sig_any, require_signal
from .rundir import (DEFAULT_DEV_LEDGER, DEFAULT_LEDGER, DEFAULT_PREREG, DEFAULT_RUNS_DIR, REPO_ROOT, file_hash, git_info,
                     make_run_dir, matches_hash, prereg_info, write_json)
from .splits import DevLedger, TestLedger, dev_days, is_dev_day, is_synthetic_symbol, walk_forward_folds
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


def _check_checkout(git: dict) -> None:
    """The official ledger lies in the main checkout, and the code must be committed (as in mmsim)."""
    if not (REPO_ROOT / ".git").is_dir():
        raise SystemExit(f"{REPO_ROOT} is a linked worktree with its own ledger; run test days from the main checkout")
    if git["dirty"] is not False:
        raise SystemExit("the git working tree is not clean; commit before a run on test days")


def run_spec(cfg: TrainConfig, hparams: dict, horizon_us: int, pool: bool) -> dict:
    """The model configuration of a run, in the form of ``mmml.prereg.model_spec``."""
    d = cfg.to_dict()
    for k in ("feature_set", "lgbm_grid", "ridge_alphas"):  # features lists the set; hparams replaces the grids
        d.pop(k)
    return {**d, "hparams": dict(hparams), "pool": pool, "horizon_us": horizon_us}


def _check_test_run(pre: dict, variant: str, cfg: TrainConfig, hparams: dict | None, horizon_us: int, pool: bool,
                    exp_id: str | None, dates: dict[str, list[int]]) -> tuple[str, dict]:
    """Refuse a test-day run that is not the registered one; returns (exp_id, hyperparameters)."""
    want = model_spec(pre, variant)
    hp = dict(want["hparams"] if hparams is None else hparams)
    diff = spec_differences(run_spec(cfg, hp, horizon_us, pool), want)
    if diff:
        raise SystemExit(f"the model configuration differs from the prereg's {variant}: " + "; ".join(diff))
    eid = model_exp_id(want)
    if exp_id not in (None, eid):
        raise SystemExit(f"exp_id {exp_id}: the experiment ID of this model configuration is {eid}")
    for s, ds in dates.items():
        need = [*dev_days(ds), *pre["test_days"].get(s, [])]
        if ds != need:
            raise SystemExit(f"{s}: the feature days differ from the prereg's test_days in {sorted(set(ds) ^ set(need))}")
    return eid, hp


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


def run_walkforward(symbols: list[str], horizon: str, cfg: TrainConfig, exp_id: str | None, feature_dir: Path,
                    runs_dir: Path = DEFAULT_RUNS_DIR, ledger_path: Path | None = None, pool: bool = False,
                    min_test_index: int = 5, hparams: dict | None = None, rerun_reason: str | None = None,
                    tradable_latency_us: int | None = None, prereg_path: Path | None = DEFAULT_PREREG,
                    variant: str = "primary", log=print) -> Path:
    horizon_us = parse_horizon(horizon)
    feature_dir = Path(feature_dir).resolve()
    dates = {s: discover_dates(feature_dir, s) for s in symbols}
    for s, ds in dates.items():
        if len(ds) <= min_test_index - 1:
            raise SystemExit(f"{s}: {len(ds)} feature days in {feature_dir}, need >= {min_test_index}")
    if pool and len({tuple(d) for d in dates.values()}) != 1:
        raise SystemExit("--pool needs the same dates for every symbol")
    git = git_info()
    evaluated = [is_dev_day(s, f.test_date) for s in symbols for f in walk_forward_folds(dates[s], min_test_index)]
    dev_run, synthetic = all(evaluated), all(is_synthetic_symbol(s) for s in symbols)
    if any(evaluated) and not dev_run:
        raise SystemExit("the folds evaluate both dev days and test days; run them separately (SPEC 7.1)")
    if not synthetic and any(is_synthetic_symbol(s) for s in symbols):
        raise SystemExit("real and synthetic symbols cannot be mixed in one run")
    ledger_path = Path(ledger_path or (DEFAULT_DEV_LEDGER if dev_run else DEFAULT_LEDGER))
    official, dev_ledger = (ledger_path.resolve() == p.resolve() for p in (DEFAULT_LEDGER, DEFAULT_DEV_LEDGER))
    if (dev_run or synthetic) and official:
        raise SystemExit(f"a run on dev days or synthetic days does not go into the test ledger {ledger_path} (SPEC 7.1)")
    if not dev_run and dev_ledger:
        raise SystemExit(f"only a run on dev days goes into the dev ledger {ledger_path} (SPEC 7.1)")
    prereg = None
    if not dev_run and not synthetic:
        if not official:
            raise SystemExit(f"test days of a real symbol need the official ledger {DEFAULT_LEDGER}, not {ledger_path}")
        prereg = prereg_info(prereg_path)
        if prereg is None:
            raise SystemExit(f"the test days need a frozen pre-registration ({prereg_path} not found, SPEC 7.1)")
        exp_id, hparams = _check_test_run(load_prereg(prereg_path), variant, cfg, hparams, horizon_us, pool, exp_id,
                                          dates)
        _check_checkout(git)
    elif not exp_id:
        raise SystemExit("a dev or synthetic run needs an exp_id")
    if synthetic:
        for f in (feature_path(feature_dir, s, d) for s in symbols for d in dates[s]):
            if not str(json.loads(f.with_suffix(".json").read_text())["featdump_version"]).startswith("synthetic"):
                raise SystemExit(f"{f.name}: not a generated file, but the symbol says so")
    prereg_sha = prereg["sha256"] if prereg else None
    ledger = DevLedger(ledger_path) if dev_run else TestLedger(ledger_path)
    # Fail fast, before any work or run dir, if a planned test day was already used.
    # The check inside ``ledger.record`` (under a lock) remains the actual guard.
    for s in symbols:
        for f in walk_forward_folds(dates[s], min_test_index):
            ledger.check(exp_id, s, f.test_date, "signal", rerun_reason, prereg_sha)

    run_dir = make_run_dir(runs_dir, exp_id)
    run_id = run_dir.name
    config = {"exp_id": exp_id, "run_id": run_id, "symbols": symbols, "pool": pool, "horizon": horizon_name(horizon_us),
              "horizon_us": horizon_us, "min_test_index": min_test_index,
              "dev_days": {s: list(dev_days(dates[s], min_test_index)) for s in symbols},
              "feature_dir": str(feature_dir), "ledger": str(Path(ledger_path)), "train": cfg.to_dict(),
              "hparams_given": hparams, "rerun_reason": rerun_reason, "tradable_latency_us": tradable_latency_us,
              "prereg": prereg, "variant": variant, "mmml_version": mmml.__version__, "command": sys.argv,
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
        hp, tune_log, source = dict(hparams), [], "prereg" if prereg else "given (--hparams)"
    write_json(run_dir / "dev_tuning.json", {"hparams": hp, "source": source, "log": tune_log})
    log(f"hyperparameters ({source}): {hp}")

    # ---- 2. walk-forward folds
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
            if prereg and any(not is_dev_day(s, fold.val_date) for s in group):
                fit_info.pop("val_loss", None)  # a prediction metric of a test day
            fp = model.fingerprint()
            mpath = run_dir / "models" / f"{gname}_{fold.test_date}.{'txt' if model.kind == 'lgbm' else 'json'}"
            mpath.parent.mkdir(parents=True, exist_ok=True)
            mpath.write_text(model.serialize())
            for s in group:
                sig_dir = run_dir / "sig" / s / f"fold_{fold.test_date}"
                # validation day: same frozen model (alpha is tuned on these predictions)
                vday = cache.day(s, fold.val_date)
                vrows, vts, vpred = predict_day(vday, model)
                vsp = sig_dir / f"{s}_{fold.val_date}.val.sig"
                write_sig(vsp, vts, vpred, vday.date, s)
                # ---- frozen: log the test-day use, then touch the test day once
                ledger.record(exp_id, s, fold.test_date, stage="signal", git_commit=git["commit"],
                              prereg_sha256=prereg_sha, run_id=run_id,
                              rerun_reason=rerun_reason, model_sha256=fp,
                              variant=variant if prereg else None)
                tday = cache.day(s, fold.test_date)
                trows, tts, tpred = predict_day(tday, model)
                tsp = sig_dir / f"{s}_{fold.test_date}.test.sig"
                write_sig(tsp, tts, tpred, tday.date, s)
                rec = {"run_id": run_id, "exp_id": exp_id, "symbol": s, "group": gname, "test_index": fold.test_index,
                       "train_dates": list(fold.train_dates), "val_date": fold.val_date, "test_date": fold.test_date,
                       "n_train": len(train), "n_val": len(val), "hparams": hp, "fit": fit_info,
                       "model_sha256": fp, "model_path": str(mpath), "params": model.params,
                       "sig": {"val": {**file_hash(vsp), "n": len(vrows)}, "test": {**file_hash(tsp), "n": len(trows)}}}
                write_json(run_dir / "folds" / f"{s}_{fold.test_date}.json", rec)
                log(f"  {s} test {fold.test_date}: signal written, model {fp[:12]}")
        del cache
        caches.pop(tuple(group))
    score_run(run_dir, log)
    log(f"done: {run_dir}")
    return run_dir


def score_run(run_dir: Path, log=print) -> dict:
    """Compute the metrics of a finished run from its stored ``.sig`` files and write them to
    ``folds/*.json`` and ``metrics.json``. A test day of a real symbol is left out, both as test
    and as validation day, until the official ledger shows that both primary arms and the run's
    own variant ran on it. Models of test days must have their ``signal`` line."""
    run_dir = Path(run_dir)
    cfg = json.loads((run_dir / "config.json").read_text())
    train, horizon_us, features = cfg["train"], cfg["horizon_us"], Path(cfg["feature_dir"])
    inputs = json.loads((run_dir / "inputs.json").read_text())
    ledger = TestLedger(DEFAULT_LEDGER)
    days: dict[tuple[str, int], tuple[FeatureDay, object]] = {}

    def allowed(s: str, d: int) -> bool:
        return is_dev_day(s, d) or is_synthetic_symbol(s) or ledger.arms_tested(s, d, cfg["variant"])

    def labelled(s: str, d: int, role: str, rec: dict) -> tuple:
        sig = run_dir / "sig" / s / f"fold_{rec['test_date']}" / f"{s}_{d}.{role}.sig"
        if not matches_hash(sig, rec["sig"][role]):
            raise ValueError(f"{sig}: differs from the file this run wrote")
        if (s, d) not in days:
            day = load_day(feature_path(features, s, d))
            if not matches_hash(day.path, inputs[day.path.name]):
                raise ValueError(f"{day.path}: the feature file changed since the run")
            days[s, d] = day, day_labels(day, horizon_us)
        day, lab = days[s, d]
        _, r = read_sig_any(sig)
        ts = day.ts_us[lab.rows]
        pos = np.minimum(np.searchsorted(r["ts_us"], ts), len(r) - 1)
        assert np.array_equal(r["ts_us"][pos], ts), "labelled rows must be a subset of signal rows"
        return day, lab, r["value"][pos].astype(np.float64)

    per_symbol: dict[str, list[dict]] = {s: [] for s in cfg["symbols"]}
    withheld: dict[str, list[int]] = {s: [] for s in cfg["symbols"]}
    cat: dict[str, list[tuple]] = {s: [] for s in cfg["symbols"]}
    versions, overlap = set(), None
    for f in sorted((run_dir / "folds").glob("*.json")):
        rec = json.loads(f.read_text())
        s = rec["symbol"]
        require_signal(cfg, rec)
        for role, d in (("val", rec["val_date"]), ("test", rec["test_date"])):
            rec[f"{role}_metrics"] = None
            if not allowed(s, d):
                continue
            day, lab, pred = labelled(s, d, role, rec)
            overlap = max(1, horizon_us // day.grid_us)
            yt = None
            if role == "test" and cfg["tradable_latency_us"] is not None:
                yt = tradable_return(day, lab, cfg["tradable_latency_us"])
            m = rec[f"{role}_metrics"] = signal_metrics(pred, lab.y, overlap, yt)
            if role == "test":
                versions.add(day.meta["featdump_version"])
                cat[s].append((pred, lab.y, yt))
                per_symbol[s].append({"test_date": d, **m})
                log(f"  {s} test {d}: IC={m['ic']:.4f} (HAC se {m['ic_se_hac']:.4f}) R2oos={m['r2_oos']:.4f} "
                    f"hit={m['hit_rate']:.4f} n={m['n']}" if m["ic"] is not None else
                    f"  {s} test {d}: IC undefined (constant)")
        if rec["test_metrics"] is None:
            withheld[s].append(rec["test_date"])
            log(f"  {s} test {rec['test_date']}: metrics withheld until the strategy runs of this day are logged")
        write_json(f, rec)

    def whole(parts: list[tuple]) -> dict | None:
        if not parts:
            return None
        p, y, yt = (None if x[0] is None else np.concatenate(x) for x in zip(*parts))
        return signal_metrics(p, y, overlap, yt)

    tune = json.loads((run_dir / "dev_tuning.json").read_text())
    metrics = {"run_id": cfg["run_id"], "exp_id": cfg["exp_id"], "horizon": cfg["horizon"], "model": train["model"],
               "objective": train["objective"], "feature_set": train["feature_set"], "pool": cfg["pool"],
               "control": train["control"], "hparams": tune["hparams"], "hparams_source": tune["source"],
               "overlap_rows": overlap, "featdump_versions": sorted(versions, key=str), "withheld_test_days": withheld,
               "per_fold": per_symbol, "summary": {s: _summary(v) for s, v in per_symbol.items()},
               "concatenated_test": {s: whole(v) for s, v in cat.items()}}
    write_json(run_dir / "metrics.json", metrics)
    return metrics


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(prog="python -m mmml.ml.walkforward", description="M7 walk-forward (SPEC 7)")
    ap.add_argument("--score", type=Path, metavar="RUN_DIR",
                    help="only (re)compute the metrics of a finished run; test days stay withheld until tested")
    ap.add_argument("--symbols", nargs="+")
    ap.add_argument("--horizon", default="1s")
    ap.add_argument("--model", choices=["lgbm", "ridge"], default="lgbm")
    ap.add_argument("--objective", choices=["l2", "huber"], default="l2")
    ap.add_argument("--features", choices=["full", "obi"], default="full")
    ap.add_argument("--pool", action="store_true", help="pool training across symbols (ablation)")
    ap.add_argument("--exp-id", help="name of a dev run; on test days it is derived from the model configuration")
    ap.add_argument("--ablation", default="primary", help="on test days: the prereg's ablation to run")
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
    if a.score:
        score_run(a.score)
        return 0
    if not a.symbols:
        ap.error("--symbols is required")
    cfg = TrainConfig(model=a.model, objective=a.objective, feature_set=a.features, seed=a.seed,
                      num_threads=a.num_threads, max_rounds=a.max_rounds, early_stopping_rounds=a.early_stopping,
                      train_stride=a.train_stride, control=a.control)
    hp = json.loads(a.hparams.read_text()) if a.hparams else None
    lat = parse_horizon(a.tradable_latency) if a.tradable_latency else None
    run_walkforward(a.symbols, a.horizon, cfg, a.exp_id, a.feature_dir, a.runs_dir, a.ledger, a.pool,
                    a.min_test_index, hp, a.rerun_reason, lat, a.prereg, a.ablation)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
