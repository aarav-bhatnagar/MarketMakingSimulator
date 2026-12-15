# Development study: quoting a side only when a fill there is predicted to be good enough

Run `20261215T223532Z_fill-gate` (`scripts/fill_gate_study.py`, stopped early: 105 full-day runs finished, 0 failed). Development days 2025-02-01 and 2025-03-01, BTCUSDT and ETHUSDT, maker fee 2 bp. Both days had been used before, so nothing here is out of sample. No test day was used.

A LightGBM model is trained on the plain AS fills of all earlier development days. It predicts what a fill of our bid or ask would have earned after H seconds, at the distance actually quoted. A side is withdrawn while its prediction is below a threshold (SPEC §6). Grid: H = 10 and 60 s; thresholds meant to keep 50% and 20% of fills; extra half-spread 1, 2 and 3 bp.

**Criteria set before the run:** net per unit traded better than plain AS at the same width, than the same model on shuffled labels, and than plain AS widened to a similar fill count, for both symbols on both days, in at least two of three widths for one horizon and threshold.

**Result: failed for all four settings.** No width passes for any setting, even without the third control.

Mean change in net per unit traded against plain AS at the same width, in bp, over symbols, days and widths (in brackets: cells that improve):

| H, s | Share to keep | Real model | Shuffled labels | Fills kept, real (median) | Fills kept, shuffled (median) |
|---|---|---|---|---|---|
| 10 | 50% | +0.09 (3 of 12) | -0.75 (4 of 12) | 61% | 44% |
| 10 | 20% | +0.55 (8 of 12) | +0.02 (4 of 12) | 28% | 14% |
| 60 | 50% | +0.28 (5 of 12) | -0.44 (7 of 12) | 57% | 44% |
| 60 | 20% | +0.44 (7 of 11) | +0.81 (7 of 10) | 26% | 17% |

Net of both symbols and both days together:

| Extra, bp | Setting | Net, USDT | Fills | Net, bp | Shuffled: net, bp |
|---|---|---|---|---|---|
| 1 | plain AS | -2,977 | 22,819 | -2.82 | |
| 1 | 10 s, 20% | -870 | 6,815 | -2.72 | -2.83 |
| 1 | 60 s, 20% | -829 | 6,274 | -2.73 | -2.76 |
| 2 | plain AS | -638 | 4,140 | -2.86 | |
| 2 | 10 s, 20% | -203 | 1,281 | -2.99 | -4.76 |
| 2 | 60 s, 20% | -175 | 1,179 | -2.80 | -1.71 |
| 3 | plain AS | -336 | 1,581 | -3.67 | |
| 3 | 10 s, 20% | -111 | 526 | -4.01 | -4.19 |

1. **The total loss falls because fewer orders fill.** With many fills (1 bp), net per unit improves by at most 0.10 bp in the pooled figures, against a loss of 2.8 bp.
2. **The mean gains come from a few thin cells.** The largest, +9.0 bp, is BTC on 2025-02-01 at 3 bp, with 66 fills. The same setting loses 4.4 bp against plain AS a month later. Shuffled labels give changes just as large, from -19.6 to +13.5 bp.
3. The model ranks fills weakly: the rank correlation on held-out hours of its training days is 0.015 to 0.047. The offline gain (`dev_fill_quality.md`) does not carry over to the simulation.

**Runs that were skipped.** The study was stopped once the finished runs had settled the outcome: a setting must beat all controls, and each had already missed at every width against plain AS or the shuffled labels.

- Not finished: H = 60 s, 20%, 3 bp on 2025-03-01, for ETH (real and shuffled) and BTC (shuffled). That width had already failed for BTC on 2025-02-01.
- Not run: all plain AS runs widened to a similar fill count. There is no result against that control.
- Not run: the 0 bp diagnostic. Orders do not depend on the fee, so the fills would be the same and the order of the arms would hardly change.

**Checks.** In the 93 gated runs, none of 81,962 fills contradicts the prediction that was available at the time, recomputed from the `.sig` files. Plain AS equals the earlier tuning runs.

**Limits.** Two evaluation days, thin cells at 2 and 3 bp, one shuffle seed, and 12 comparisons per setting without intervals. Thresholds come from predictions cross-fitted over hours of the training days, because in-sample predictions would keep far fewer fills than intended. The gate stays in the code, off by default.
