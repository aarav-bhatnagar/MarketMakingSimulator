# Development study: the cost of a trade that must be made, in the full simulator

Run `20261216T000513Z_execution-sim` (`scripts/execution_sim_study.py`; 462 mmsim runs at commits `a411b02` and `3c1ec3a`, which differ only in the number of workers). Development days only; no test day was used.

**Result: the pass criterion is not met.** At the 30 s deadline the LightGBM forecast does not lower the cost against an order that rests at the touch without any signal, on either symbol. It does not beat top-of-book imbalance either.

## Set-up

Parent orders of 1,000 USDT, random side, arrive every 40 s (deadline + 10 s) and must be done within the deadline (SPEC §5.1). Cost is measured against the mid at arrival, with fees (maker 2 bp, taker 5 bp). Policies: (a) cross at once; (b) rest at the touch, cross at the deadline, no signal; (c) b with top-of-book imbalance; (d) b with the LightGBM 1 s forecast; (e) d with the forecast moved by two hours, tuned itself; (e-d) the same with the settings of d.

The model was trained on 2024-12-01 and 2025-01-01, with early stopping on 2025-02-01. Settings were chosen on 2025-02-01: 12 common ones for b, then 12 for each of b to e around the best of them. 2025-03-01 was run once with the frozen settings. Runs are paired by parent; intervals are 95%, from 141 blocks of 10 minutes, 10,000 resamples. The criterion was fixed beforehand: d cheaper than b with the interval above zero on both symbols, and no such saving for the control.

## Primary comparison: 30 s, 5 ms latency, 2,113 parents per symbol

| Policy | BTC cost (bp) | BTC 95th pct. | BTC maker share | ETH cost (bp) | ETH 95th pct. | ETH maker share |
|---|---|---|---|---|---|---|
| a cross at once | 5.010 | 5.01 | 0% | 5.037 | 5.12 | 0% |
| b rest, no signal | 2.927 | 6.52 | 98.3% | 2.938 | 6.80 | 99.8% |
| c imbalance | 2.931 | 6.59 | 98.3% | 2.949 | 7.57 | 99.1% |
| d LightGBM | 2.920 | 6.61 | 98.3% | 2.978 | 7.76 | 99.0% |
| e shifted | 2.927 | 6.52 | 98.3% | 2.936 | 7.13 | 99.3% |
| e-d shifted, settings of d | 2.990 | 6.78 | 97.5% | 2.973 | 7.11 | 99.5% |

Every parent completed within its deadline.

| Saving (bp) | BTC | ETH |
|---|---|---|
| b against a | 2.083 [2.007, 2.157] | 2.099 [2.023, 2.172] |
| c against b | -0.004 [-0.016, 0.006] | -0.011 [-0.075, 0.050] |
| **d against b** | **0.007 [-0.012, 0.023]** | **-0.040 [-0.118, 0.036]** |
| d against c | 0.011 [-0.005, 0.025] | -0.029 [-0.086, 0.026] |
| e against b | 0.000 | 0.002 [-0.048, 0.049] |
| e-d against b | -0.063 [-0.090, -0.038] | -0.034 [-0.089, 0.020] |

## Checks at 30 s: saving of d against b (bp)

| Variant | BTC | ETH |
|---|---|---|
| 20 ms latency | 0.006 [-0.010, 0.022] | -0.003 [-0.075, 0.069] |
| 100 ms latency | -0.006 [-0.027, 0.011] | -0.011 [-0.073, 0.052] |
| cancels from the front | 0.009 [-0.008, 0.025] | 0.008 [-0.059, 0.075] |
| cancels from the back | 0.001 [-0.021, 0.021] | -0.034 [-0.118, 0.048] |
| crossing on the next depth message | 0.007 [-0.012, 0.023] | -0.040 [-0.118, 0.036] |

d against c includes zero in all of them. The cost of b depends on the cancel model (BTC 2.70 to 3.12, ETH 2.85 to 3.00 bp), but its saving against crossing stays between 1.9 and 2.3 bp.

## Other deadlines

| Deadline | Symbol | b (bp) | c against b | d against b |
|---|---|---|---|---|
| 10 s | BTC | 3.275 | 0.000 (signal off) | 0.000 (signal off) |
| 10 s | ETH | 3.072 | -0.005 [-0.018, 0.008] | 0.000 (signal off) |
| 60 s | BTC | 2.967 | 0.044 [0.005, 0.083] | 0.038 [-0.033, 0.106] |
| 60 s | ETH | 3.080 | 0.010 [-0.034, 0.054] | 0.000 (signal off) |

"Signal off": tuning chose the setting that ignores the signal. The one interval above zero, c at 60 s on BTC, is a secondary comparison among many and is no evidence by itself.

## Reading

1. **Resting is what saves money.** It lowers the cost by about 2.1 bp, from 5.0 to 2.9 bp, without a signal. The offline study (`dev_execution_timing.md`) saved 0.4 to 0.6 bp against crossing at once, a baseline that is itself 2.1 bp worse than resting.
2. **The fee gap probably explains the null.** Crossing costs 3 bp more in fees than a maker fill, several times what the offline study gained from timing. In tuning, no policy chose to cross on a signal. What remained was staying out of the book while the signal expects a better price, and this gained nothing measurable.
3. On BTC the same rule with a misaligned forecast costs 0.063 bp, against no loss with the aligned one, so the forecast does carry timing information. It only pays back the cost of staying out of the queue.
4. The average hides the tail: resting has a higher 95th percentile than crossing (6.5 to 6.8 against 5.0 to 5.1 bp), because the price sometimes runs away first. Signals did not reduce it.

## Limits

- One evaluation day per symbol, already seen in earlier development studies. The intervals cover variation within that day, not between days. They do not exclude small gains: up to about 0.02 bp on BTC and 0.04 bp on ETH at 30 s.
- The control e tuned itself to "signal off" on BTC, and on ETH differs from b only in its re-peg distance, so its silence says little. e-d is the informative control.
- Only the 1 s forecast and simple threshold rules were tested. A model trained directly on the value of waiting was not.
- 1,000 USDT is far below the size at the touch, and no impact is modelled. Larger orders would behave differently.
- Maker fills depend on the queue model. Moving an order waits for the simulator's cancel report (about 55 ms), the same for all policies.
