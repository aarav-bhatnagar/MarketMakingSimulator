# Walk-forward evaluation: AS against AS+ML

**Note in the pre-registration:** Frozen 2026-12-16. No ML use passed on the development days (results/summary/dev_*.md), so no improvement is expected; this is the one planned out-of-sample test of the original question. The days-ahead ranking study failed its own final test the same day, which is why these days are used.

Run `20261216T135029Z_walkforward`, pre-registration `7437d6427ca5`, commit `2e50056d`. 16 symbol-days on 8 test dates (BTCUSDT, ETHUSDT), 1 s label horizon. PnL is in USDT, net of fees.

## Result

**No evidence of improvement.** The 95% interval of the Sharpe difference is -17.00 to -3.25, below zero; the day-level test does not confirm a deterioration (p = 0.055). Both Sharpe ratios are negative: both arms lose money, and a smaller loss is not a profit.

| Arm | Sharpe | 95% CI | Lo-adjusted | Marked at exit price | Net per symbol-day | Days > 0 | Max drawdown |
|---|---:|---:|---:|---:|---:|---:|---:|
| AS | -22.61 | -31.86 to -13.15 | -22.61 | -22.60 | -22.88 | 0/16 | 390.2 |
| AS+ML | -32.73 | -41.56 to -23.42 | -32.73 | -32.73 | -34.45 | 0/16 | 557.2 |
| Fill-matched AS | -21.68 | -30.95 to -12.16 | -21.68 | -21.67 | -21.93 | 0/16 | 375.0 |
| Flat | n/a | n/a | n/a | n/a | 0.00 | 0/16 | 0.0 |

| AS+ML minus AS | Estimate | 95% CI | One-sided p |
|---|---:|---:|---:|
| Sharpe difference (block bootstrap, studentized) | -10.12 | -17.00 to -3.25 | 0.997 |
| Net PnL per symbol-day, difference (Wilcoxon on dates) | -11.57 | -26.08 to 2.94 (t) | 0.961 |
| BTCUSDT only, Sharpe difference (descriptive) | -8.56 | -18.96 to 1.84 | not tested |
| ETHUSDT only, Sharpe difference (descriptive) | -11.38 | -21.03 to -1.73 | not tested |

An improvement is claimed only if the bootstrap interval lies above zero and the Wilcoxon p-value is at most 0.05. Sharpe changes are differences, never percentages, because a ratio of negative numbers has no meaning. Bootstrap: 10,000 paired resamples, mean block 1.0 min, dates resampled jointly for all symbols.

![Cumulative net PnL](walkforward_cumulative.png)

![Daily differences](walkforward_daily_difference.png)

## Where the PnL comes from

| USDT per symbol-day | Spread capture | Inventory | Maker fees | Exit cost | Net | Fills | Notional traded |
|---|---:|---:|---:|---:|---:|---:|---:|
| AS | 15.2 | -21.8 | 16.0 | 0.3 | -22.9 | 140 | 80,572 |
| AS+ML | 18.5 | -30.5 | 22.2 | 0.3 | -34.5 | 200 | 111,483 |
| Fill-matched AS | 14.9 | -21.3 | 15.3 | 0.3 | -21.9 | 133 | 76,950 |
| Flat | 0.0 | 0.0 | 0.0 | 0.0 | 0.0 | 0 | 0 |

| Per unit traded (bp of notional) | Spread capture | Adverse selection, 1 s | Inventory | Maker fees | Net | Mean position (orders) | Time at limit |
|---|---:|---:|---:|---:|---:|---:|---:|
| AS | 1.88 | -2.57 | -2.70 | 1.99 | -2.84 | 0.61 | 1.0% |
| AS+ML | 1.66 | -2.43 | -2.73 | 1.99 | -3.09 | 0.63 | 0.8% |
| Fill-matched AS | 1.94 | -2.57 | -2.77 | 1.99 | -2.85 | 0.60 | 1.0% |

Net = spread capture + inventory - maker fees - exit cost. Adverse selection is the mid move after a fill; it is part of inventory, not a further term. All fills are passive except the end-of-day exit.

![PnL per unit traded](walkforward_decomposition.png)

**Same number of fills.** Fill-matched AS reached the AS+ML fill count on 2 of 16 symbol-days; the others are not valid controls.

## Settings chosen on the validation days

Highest net PnL per minute with at least 100 fills. Where no setting reached the floor, the one with the most fills was taken (marked *): AS on 0 and AS+ML on 0 of 16 symbol-days.

| Test day | AS | AS+ML | AS net | AS+ML net | AS fills | AS+ML fills | IC | R2 |
|---|---|---|---:|---:|---:|---:|---:|---:|
| BTCUSDT 20250401 | extra 3.5 bp, gamma 1/bp | extra 3 bp, gamma 1/bp, alpha 2 | -19.8 | -19.8 | 70 | 91 | 0.399 | 0.1024 |
| ETHUSDT 20250401 | extra 4 bp, gamma 1/bp | extra 3 bp, gamma 1/bp, alpha 0.5 | -26.6 | -26.0 | 99 | 148 | 0.358 | 0.0702 |
| BTCUSDT 20250501 | extra 2.5 bp, gamma 1/bp | extra 3 bp, gamma 1/bp, alpha 2 | -19.3 | -14.3 | 189 | 117 | 0.390 | 0.0979 |
| ETHUSDT 20250501 | extra 6 bp, gamma 0.1/bp | extra 5 bp, gamma 0.1/bp, alpha 1 | -64.3 | -77.9 | 284 | 430 | 0.374 | 0.0675 |
| BTCUSDT 20250601 | extra 3.5 bp, gamma 0.1/bp | extra 3 bp, gamma 0.1/bp, alpha 1 | -15.4 | -15.6 | 102 | 109 | 0.377 | 0.1102 |
| ETHUSDT 20250601 | extra 4.5 bp, gamma 1/bp | extra 5 bp, gamma 1/bp, alpha 0.5 | -20.1 | -13.5 | 182 | 145 | 0.402 | 0.0912 |
| BTCUSDT 20250701 | extra 3 bp, gamma 1/bp | extra 3 bp, gamma 0.1/bp, alpha 1 | -6.1 | -23.2 | 56 | 84 | 0.415 | 0.1316 |
| ETHUSDT 20250701 | extra 6 bp, gamma 1/bp | extra 5 bp, gamma 1/bp, alpha 0.5 | -2.4 | -10.6 | 71 | 88 | 0.421 | 0.1074 |
| BTCUSDT 20250801 | extra 2 bp, gamma 1/bp | extra 2 bp, gamma 1/bp | -45.3 | -45.3 | 225 | 225 | 0.477 | 0.1493 |
| ETHUSDT 20250801 | extra 6 bp, gamma 0.1/bp | extra 5 bp, gamma 0.1/bp, alpha 1 | -23.3 | -33.9 | 316 | 526 | 0.343 | 0.0713 |
| BTCUSDT 20250901 | extra 3.5 bp, gamma 0.1/bp | extra 3 bp, gamma 0.1/bp, alpha 1 | -41.9 | -99.7 | 71 | 126 | 0.482 | 0.1518 |
| ETHUSDT 20250901 | extra 6 bp, gamma 1/bp | extra 5 bp, gamma 1/bp, alpha 0.5 | -9.0 | -14.4 | 38 | 98 | 0.396 | 0.0841 |
| BTCUSDT 20251001 | extra 2.5 bp, gamma 1/bp | extra 2 bp, gamma 1/bp, alpha 2 | -25.9 | -41.1 | 176 | 244 | 0.443 | 0.1285 |
| ETHUSDT 20251001 | extra 4.5 bp, gamma 1/bp | extra 3 bp, gamma 1/bp, alpha 0.5 | -35.7 | -109.0 | 254 | 638 | 0.412 | 0.0716 |
| BTCUSDT 20251101 | extra 3.5 bp, gamma 0.1/bp | extra 3 bp, gamma 1/bp, alpha 2 | -10.8 | -6.8 | 62 | 88 | 0.375 | 0.0582 |
| ETHUSDT 20251101 | extra 5 bp, gamma 1/bp | extra 5 bp, gamma 1/bp | -0.1 | -0.1 | 48 | 48 | 0.419 | 0.0298 |

## How much was tried

- Test days: 64 logged simulations in the test ledger, of which 0 repeats.
- Development days: 47 trials with 1,173 runs, 17 failures, as listed in the pre-registration:

| Trial | Purpose | Days | Runs | Failures |
|---|---|---:|---:|---:|
| `20261214T193115Z_dev-lgbm-1s` | Signal study: LightGBM with all features at the horizon in the name, trained on d1-d2, early stopping on d3, evaluated on d4 | 4 | 1 | 0 |
| `20261214T193246Z_dev-lgbm-5s` | Signal study: LightGBM with all features at the horizon in the name, trained on d1-d2, early stopping on d3, evaluated on d4 | 4 | 1 | 0 |
| `20261214T193349Z_dev-ridge-1s` | Signal study: ridge regression as the linear reference, same split | 4 | 1 | 0 |
| `20261214T193422Z_dev-ridge-5s` | Signal study: ridge regression as the linear reference, same split | 4 | 1 | 0 |
| `20261214T193452Z_dev-lgbm-1s-obi` | Signal study: LightGBM with order-book imbalance only, same split | 4 | 1 | 0 |
| `20261214T193559Z_dev-lgbm-1s-shuffle` | Negative control: LightGBM on permuted labels, same split | 4 | 1 | 0 |
| `20261215T011813Z_as_default_BTCUSDT_20241201` | First AS smoke run of M5, 90 minutes including the warm-up, default settings (gamma 0.001, latency 5 ms). Two runs with the same settings; the engine changed in between, hence the different results | 1 | 1 | 0 |
| `20261215T012150Z_as_default_BTCUSDT_20241201` | First AS smoke run of M5, 90 minutes including the warm-up, default settings (gamma 0.001, latency 5 ms). Two runs with the same settings; the engine changed in between, hence the different results | 1 | 1 | 0 |
| `20261215T012242Z_as_lat0_BTCUSDT_20241201` | M5 check on the same 90 minutes: entry and cancel latency 0 | 1 | 1 | 0 |
| `20261215T012242Z_flat_BTCUSDT_20241201` | M5 check on the same 90 minutes: no quotes | 1 | 1 | 0 |
| `20261215T012243Z_as_g01_BTCUSDT_20241201` | M5 check on the same 90 minutes: gamma 0.01 | 1 | 1 | 0 |
| `20261215T012243Z_as_g0_BTCUSDT_20241201` | M5 check on the same 90 minutes: gamma 0 | 1 | 1 | 0 |
| `20261215T012328Z_as_lat50_BTCUSDT_20241201` | M5 check on the same 90 minutes: entry and cancel latency 50 ms | 1 | 1 | 0 |
| `20261215T012329Z_as_entry0_BTCUSDT_20241201` | M5 check on the same 90 minutes: entry latency 0, cancel latency 5 ms | 1 | 1 | 0 |
| `20261215T123544Z_smoke1h_BTCUSDT_20241201` | Simulator smoke run on one hour, default settings | 1 | 1 | 0 |
| `20261215T123651Z_smokeday_BTCUSDT_20241201` | Simulator smoke run on a whole day, default settings | 1 | 1 | 0 |
| `20261215T125733Z_smoke1h_BTCUSDT_20241201` | Simulator smoke run on one hour, default settings | 1 | 1 | 0 |
| `20261215T130010Z_before_BTCUSDT_20241201` | Reference run before the M5 audit fixes | 1 | 1 | 0 |
| `20261215T131610Z_after_BTCUSDT_20241201` | The same run after the M5 audit fixes | 1 | 1 | 0 |
| `20261215T131748Z_fm1500_BTCUSDT_20241201` | Check of the fill_matched search with a target of 1500 fills | 1 | 1 | 0 |
| `20261215T131820Z_fm3000_BTCUSDT_20241201` | Check of the fill_matched search with a target of 3000 fills | 1 | 1 | 0 |
| `20261215T133048Z_tune-as1` | AS tuning study: extra half-spread, gamma, requote threshold and quote age on d1-d4 | 4 | 272 | 0 |
| `20261215T153648Z_ml-first-look` | AS against AS+ML at matched widths over alpha, on d3 and d4 | 2 | 101 | 0 |
| `20261215T174232Z_bp-check-ticks_BTCUSDT_20250101` | Check that settings in basis points and in ticks give the same run | 1 | 1 | 0 |
| `20261215T174250Z_bp-check-bp_BTCUSDT_20250101` | Check that settings in basis points and in ticks give the same run | 1 | 1 | 0 |
| `20261215T174744Z_defensive-ml` | Signal used only to widen the threatened side (beta), horizons 1 s, 5 s and 30 s, on d3 and d4 | 2 | 108 | 0 |
| `20261215T175837Z_signal-validity_BTCUSDT_20250301` | Independent recomputation of obi_1 and the label from raw events | 1 | 1 | 0 |
| `20261215T181025Z_signal-validity_BTCUSDT_20250301` | Independent recomputation of obi_1 and the label from raw events | 1 | 1 | 0 |
| `20261215T181730Z_dev-lgbm-30s` | Signal study: LightGBM with all features at the horizon in the name, trained on d1-d2, early stopping on d3, evaluated on d4 | 4 | 1 | 0 |
| `20261215T220321Z_fill-quality` | Offline ranking of AS fills by predicted net result, horizons 1 to 300 s, trained on earlier dev days, ranked on d3 and d4 | 0 | 0 | 0 |
| `20261215T223532Z_fill-gate` | Fill-quality model used in simulation: a side is quoted only while its predicted net result per fill is above a threshold; horizons 10 s and 60 s, trained on earlier dev days, run on d3 and d4, with shuffled-label and fill-matched controls | 2 | 108 | 3 |
| `20261215T234335Z_diagnose-losses` | Markouts of AS fills and forecast size by horizon, d1-d4 | 0 | 0 | 1 |
| `20261215T234438Z_reaction-speed` | Plain AS at decision intervals of 100 and 10 ms and latencies of 5 and 1 ms, d3 and d4 | 2 | 32 | 0 |
| `20261215T234755Z_execution-timing` | Cost saved by timing a compulsory taker trade with the forecast; threshold from d3, applied to d4 | 0 | 0 | 0 |
| `20261216T000513Z_execution-sim` | Cost of compulsory trades in the full simulator: crossing at once, resting without a signal, with imbalance, with the LightGBM forecast and with the forecast shifted by two hours; settings from d3, evaluated once on d4 | 2 | 466 | 4 |
| `20261216T030907Z_jump-reversal` | Offline check of quotes 5 to 30 bp from the mid, filled by jumps and held for 1 to 30 minutes; d1-d4, stop rule fixed beforehand, not simulated | 0 | 0 | 1 |
| `20261216T124045Z_volatility` | LightGBM against HAR for the next hour's realised variance, BTC and ETH; free Binance history, screened on 2022-2023 | 0 | 0 | 1 |
| `20261216T124157Z_daily-ml` | LightGBM ranks of 40 perpetuals for the coming week against linear, momentum and shuffled-label arms; free Binance history, screened on 2022-2023 | 0 | 0 | 1 |
| `20261216T124437Z_volatility` | LightGBM against HAR for the next hour's realised variance, BTC and ETH; free Binance history, screened on 2022-2023 | 0 | 0 | 1 |
| `20261216T125137Z_daily-ml` | LightGBM ranks of 40 perpetuals for the coming week against linear, momentum and shuffled-label arms; free Binance history, screened on 2022-2023 | 0 | 0 | 1 |
| `20261216T125246Z_volatility` | LightGBM against HAR for the next hour's realised variance, BTC and ETH; free Binance history, screened on 2022-2023 | 0 | 0 | 1 |
| `20261216T125441Z_daily-ml` | LightGBM ranks of 40 perpetuals for the coming week against linear, momentum and shuffled-label arms; free Binance history, screened on 2022-2023 | 0 | 0 | 1 |
| `20261216T132602Z_daily-ml-final` | LightGBM ranks of 40 perpetuals for the coming week against linear, momentum and shuffled-label arms; free Binance history, screened on 2022-2023 | 0 | 0 | 1 |
| `20261216T132625Z_volatility-final` | LightGBM against HAR for the next hour's realised variance, BTC and ETH; free Binance history, screened on 2022-2023 | 0 | 0 | 1 |
| `m11-day-loop-check` | M11 check that moving the day loop into the core left runs unchanged, on a 16-minute slice; temporary directories | 1 | 7 | 0 |
| `m4-execsmoke` | M4 smoke run of the execution simulator with a join-the-touch quoter, one hour; repeated with the same settings for the cancel models, the audit fixes and the timings (results/m4perf/*.txt, docs/PROJECT.md sections 6.2 and 10) | 1 | 1 | 0 |
| `replay-performance-checks` | Timing of the replay path and check that each optimisation leaves the results unchanged, on parts of dev days; temporary directories, state of 2026-12-15 18:20 while that work was still going on | 4 | 52 | 0 |

