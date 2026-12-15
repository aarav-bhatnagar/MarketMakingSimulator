# mmml.ml — M7 design notes (draft text for PROJECT.md / RESEARCH.md)

Status: built and tested against SYNTHETIC feature files only (`mmml.ml.synthetic`). No real
results exist yet; nothing here may be quoted as a result.

## Pipeline
1. `featio` reads `data/features/{SYM}_{YYYYMMDD}.npy` + `.json` and looks columns up by name.
   The sidecar key `gaps_us: [[start_us, end_us], ...]` holds reconnect gaps; a file without it
   is refused.
2. `labels`: `y[T] = log mid[T+h] − log mid[T]`. A row is dropped when T+h is past the end of
   the day or not on the grid, when valid==0 at T or T+h, when (T, T+h] intersects a closed
   gap [s, e], when T < warmup_end_ts_us, or when mid is non-finite.
3. `splits`: d_1..d_4 are the fixed dev dates (never test days); other first days are refused. For i ≥ 5: train d_1..d_{i−2},
   validate d_{i−1}, test d_i.
4. Dev phase (`train.tune_on_dev`): one global hyperparameter choice (LightGBM grid point or
   ridge alpha). It trains on d_1..d_3, validates on d_4, and picks the best mean validation
   Spearman IC over the training groups. `--hparams FILE` skips this step, and test runs take
   the hyperparameters from the prereg.
5. Per fold (`train.fit_fold`): fixed hyperparameters, with early stopping on d_{i−1} only.
   There is no refit. The same frozen model writes `<SYM>_<val>.val.sig` (for α tuning) and
   `<SYM>_<test>.test.sig`.
6. `results/test_ledger.jsonl` gets one line (exp_id, stage, symbol, day, git commit,
   prereg sha256, timestamp, run_id, model sha256, rerun_reason) **before** the test day is
   read. A repeat of (exp_id, stage, symbol, day) raises `TestDayReused` unless
   `--rerun-reason` is given, and the rerun is still logged. A pre-check fails before any
   run dir is created. The check and the append run under a lock file. `stage="signal"`
   here; the mmsim backtest logs `stage="simulate"`. Runs on dev days only go to
   `results/dev_ledger.jsonl` with a null prereg hash (SPEC §7.1).
7. Run dir `results/runs/<UTC>_<exp-id>/` holds config.json (with the prereg hash),
   git.json, inputs.json (size + full-file BLAKE2b), dev_tuning.json,
   folds/*.json, models/*, sig/*, and metrics.json.

## Metrics
On test days they are withheld until both primary arms have finished test runs (SPEC §7.1);
`walkforward --score RUN_DIR` adds them from the stored `.sig` files.

- **IC:** Spearman.
- **IC SEs:** HAC (Newey–West, Bartlett, lag = max(2·h/grid, 4(n/100)^{2/9})) and batch
  means (20 contiguous blocks). Both are computed on z = product of the standardised ranks.
- **r2_oos:** benchmark is the zero forecast. The sklearn r2 is kept for reference.
- **hit_rate:** excludes y==0 and pred==0.
- **ic_tradable** (`--tradable-latency`): IC against the return from the first grid row
  ≥ T+latency to T+h. This is conservative: on a 100 ms grid it drops the first 100 ms. An
  exact version needs a featdump column for the mid at T+latency.

## Determinism
LightGBM uses seed, bagging_seed, feature_fraction_seed and data_random_seed,
deterministic=true, force_col_wise=true, fixed num_threads, and device_type=cpu. Bagging and
feature fraction are off. Two runs give byte-identical .sig files and model files (tested).

## Design choices (alternatives)
- **Label scale:** train on y·1e4 (bp) so the Huber delta and LightGBM tolerances are well
  conditioned. Predictions are scaled back, and the .sig value is a plain log-return.
  Huber delta = 1·std of the scaled training labels. The alternative was raw labels, where
  the default delta 0.9 would make Huber identical to L2.
- **Selection metric:** validation IC. The alternative was validation MSE. α later absorbs
  the scale, so ranking skill is what matters. Early stopping uses the objective's own metric.
- **No refit on train+val:** required by A1-S7.
- **Ridge preprocessing:** median imputation, winsorisation at the [0.1%, 99.9%] training
  quantiles, then standardisation. All of these are fitted on the training days.
- **Signal rows:** valid==1, T ≥ warmup end, and T not strictly inside a gap. ts_us is not
  shifted, because mmsim adds the model latency.
- **Pooled mode:** one model per fold on both symbols. It requires identical date lists and
  has no symbol indicator feature.
- **Shuffle control:** permutes every label the model sees (train, early-stopping val, dev
  tuning). With only the training labels permuted, early stopping on true validation labels
  selected noise models with a real val-day signal (test IC t≈3.4 on synthetic data). That
  is legitimate model selection, but a bad negative control.
- **`--train-stride k`:** optional thinning of the training rows only. Labels overlap 10×/50×,
  so the information loss is small if memory is tight (12 days × ~0.8M rows × 22 features).

## Ambiguities resolved
- **Gap interval semantics:** closed [s, e]. The window is (T, T+h], so T = e is kept.
- **Validation-day .sig:** it comes from the fold-i model, which early-stopped on that same
  day. That gives mild in-sample optimism for α tuning, and SPEC A1-S7 accepts it.
- **"Global" hyperparameters:** one set per experiment, using the mean dev IC across
  symbols (or pooled).
- **Ledger key:** includes `stage`, so that the signal and simulate stages can each touch a
  test day once.
- **Open items:** the mmsim backtest calls (AS vs AS+ML, α/γ grids) are not built yet. They
  need M5 and the C++ AS+ML.
