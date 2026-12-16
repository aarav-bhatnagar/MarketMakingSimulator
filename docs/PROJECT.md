# Design and Evaluation Report

How the simulator works, how it was checked, and what it has shown. The research background is in [RESEARCH.md](RESEARCH.md), and the exact formats and rules are in [SPEC.md](../SPEC.md).

**Contents:** [Summary](#1-summary) · [Architecture](#2-architecture) · [Data](#3-data) · [Simulator](#4-simulator) · [Strategy and signal](#5-strategy-and-signal) · [Evaluation protocol](#6-evaluation-protocol) · [Findings](#7-findings) · [Verification](#8-verification) · [Performance](#9-performance) · [Limitations](#10-limitations) · [Design decisions](#11-design-decisions) · [Reproducing the work](#12-reproducing-the-work)

## 1. Summary

A market maker quotes a price to buy and a price to sell, and earns the gap between them. It loses money when the price moves while it holds a position (inventory risk), and when its orders fill just before the price moves against it (adverse selection).

The Avellaneda-Stoikov (AS) model manages the first risk but assumes that the next price move cannot be predicted. Order-book data suggests that it can, over a few seconds. This project asks whether a LightGBM forecast of that move improves the strategy once latency, fees and queue position are included.

| | Status |
|---|---|
| Simulator | Complete, and checked against 2.66 billion real market events |
| Price forecast | Predicts the next second well: average rank correlation 0.42 for BTC and 0.39 for ETH on eight unseen dates |
| Market making with the forecast | **No improvement.** On the unseen dates it lost more than the baseline, and both lost money ([section 7](#the-final-test)) |
| Volatility forecast | **Confirmed.** Error 10.7% (BTC) and 8.5% (ETH) below the standard model on 2024 to 2026 ([section 7](#volatility-can-be-forecast-better)) |

## 2. Architecture

```mermaid
flowchart LR
    A[Tardis CSV files] -->|Python| B[Binary event files]
    B --> C[featdump: features]
    C -->|Python| D[LightGBM forecasts]
    B --> E[mmsim: backtest]
    D --> E
    E -->|Python| F[Statistics and report]
    E --> G[Browser build]
```

- **One implementation of each feature.** Features are computed only in C++, so training and backtesting cannot disagree.
- **Forecasts arrive as a timestamped file.** The simulator releases each one only after a modelled delay, which makes lookahead easy to rule out.
- **A portable core.** The engine is standard C++20. The same code runs natively and, compiled to WebAssembly, on the [project site](https://aarav-bhatnagar.github.io/MarketMakingSimulator/).

## 3. Data

Binance USDT-margined perpetual futures, from the free Tardis.dev samples: the first day of each month from December 2024 to November 2025. Each day has every order-book update and every trade, with exchange and local timestamps in microseconds.

| Symbol | Days | Book updates | Trades | Events |
|---|---:|---:|---:|---:|
| BTCUSDT | 12 | 1,219,427,169 | 31,732,993 | 1,251,160,162 |
| ETHUSDT | 12 | 1,357,431,827 | 55,665,239 | 1,413,097,066 |
| **Total** | **24** | **2,576,858,996** | **87,398,232** | **2,664,257,228** |

![Events per symbol-day](images/data_summary.png)

*Events per symbol-day, with the trade share above each bar. Source: `python -m mmml.data.plot_summary`. Per-day figures are in the [data summary](../results/summary/data_summary.md).*

Events are replayed in order of local time, which is what a trading client would have seen. The median feed delay is 2.6 to 3.7 ms. The feed reconnects up to a few times a day, so the book is rebuilt from a new snapshot when that happens.

## 4. Simulator

### Order book

Each side is a dense array indexed by price, with a bitmap to find the next non-empty level. Updates and lookups take constant time and allocate no memory. The array covers 2²¹ ticks because the real feed updates prices far from the market: with a narrower array, 6% of updates took a slow path.

### Matching engine

Orders match by price, then by time. Each price level is a first-in, first-out list, and orders come from a pre-allocated pool, so adding, changing and cancelling take constant time. A simple version built on `std::map` and `std::list` is kept as the reference for testing and speed comparison.

### Execution model

Our orders join the same queues as the recorded market, so they fill only after the volume ahead of them has gone.

| Effect | Model |
|---|---|
| Latency | Orders and cancels take 5 ms to arrive. An order can still fill while its cancel is on the way |
| Queue position | Rebuilt from level sizes. Cancels are spread evenly through the queue, with pessimistic and optimistic variants |
| Price moving through a quote | Our order fills, even if no trade was printed at that price |
| Orders that would cross the spread on arrival | Rejected, as for a real post-only order |
| Fees | Maker 2 bp, taker 5 bp (1 bp is 0.01%) |
| Inventory | Hard limit that includes orders in flight. The position is closed at market at the end of the day, and that cost is counted |

## 5. Strategy and signal

**Baseline.** AS quotes around a reservation price that leans away from the current position: `r = s − qγσ²τ`, where `s` is the mid price, `q` the position, `γ` the risk aversion, `σ²` the variance rate and `τ` the horizon. The spread is `γσ²τ + (2/γ) ln(1 + γ/k)`, where `k` is fitted each day from the first 30 minutes. An extra half-spread can be added. Quotes are reviewed every 100 ms.

**Forecast.** LightGBM predicts the change in the mid price over the next second. Its inputs are order-book imbalance, order flow, recent trades, spread and volatility.

**Combination.** Three uses of machine learning were tried: moving both quotes by the forecast, widening only the threatened quote, and withdrawing a quote when a fill there is predicted to be poor. With each one switched off, the strategy is the baseline exactly.

## 6. Evaluation protocol

- **Separate days.** The first four dates are for development. The other eight are for testing, and each is to be run once with frozen settings.
- **Walk-forward.** Each test day uses a model trained only on earlier days. The day before it in the sample is used for tuning.
- **Equal effort.** The baseline and the machine-learning variant get the same number of tuning attempts.
- **Net results.** Sharpe ratios use one-minute profit and loss after fees and the closing trade.
- **A claim needs two tests to agree:** a paired block-bootstrap 95% interval that excludes zero, and a one-sided Wilcoxon test across dates.

The rules are enforced by the software. `mmsim` refuses to run a test day unless a frozen registration matches the run field by field, and it logs every attempt.

One rule was relaxed after the settings were frozen. The first start stopped on a development day because the frozen file left out one field, the upper limit of a search over quote widths. The program now reads that omission as the documented default. The frozen file did not change, and no test day had been traded.

Eight dates is a small sample. On development data, they would reliably detect only a difference of about 39 USDT per symbol-day, or 14 in annualised Sharpe ([power note](../results/summary/power_note.md)).

## 7. Findings

### The final test

The market maker was run with and without the forecast on eight dates that had never been used, for BTC and ETH. Settings were [frozen beforehand](../configs/prereg.json) and every day was run once.

| Per coin and day | Without forecast | With LightGBM |
|---|---:|---:|
| Net result | −22.9 USDT | −34.5 USDT |
| Profitable days | 0 of 16 | 0 of 16 |
| Net result per unit traded | −2.84 bp | −3.09 bp |
| Fills | 140 | 200 |
| Annualised Sharpe ratio | −22.6 | −32.7 |

![Cumulative net result over the test dates](../results/summary/walkforward_cumulative.png)

*Run `20261216T135029Z_walkforward`, 64 simulations of test days, none repeated; [full report](../results/summary/walkforward_report.md).*

The Sharpe ratio is 10.1 lower with the forecast, with a 95% interval from 3.2 to 17.0 lower. The test across dates does not confirm that it is worse (p = 0.055), so the conclusion is that there is **no evidence of improvement**, not that harm is proven.

The forecast itself held up: its rank correlation was between 0.34 and 0.48 on every test day. It made the market maker trade about 40% more, and the average trade lost money. The sections below explain why, using the development days.

### The forecast works

| Model, 1 s ahead | BTC | ETH |
|---|---:|---:|
| LightGBM | 0.452 | 0.384 |
| Linear model, same features | 0.438 | 0.378 |
| LightGBM, imbalance features only | 0.441 | 0.382 |
| LightGBM, shuffled labels (control) | 0.017 | −0.021 |

*Rank correlation with the realised move on a development day. Source: [signal study](../results/summary/dev_signal_study.md).*

Most of the information is in order-book imbalance. LightGBM adds little to it.

### The baseline loses money

No setting with at least 100 fills on every day is profitable at a 2 bp maker fee. Wider quotes earn more per fill, but the price then moves further against them.

![Net PnL per day against quote width](images/dev_tuning_as.png)

*AS without machine learning. Run `20261215T133048Z_tune-as1`; [full study](../results/summary/dev_tuning_as.md).*

### The forecast does not fix it

| Use of machine learning | Result |
|---|---|
| [Move both quotes](../results/summary/dev_ml_first_look.md) | Total loss falls by up to 38%, through less trading. Loss per unit stays near 2.85 bp |
| [Widen the threatened quote](../results/summary/dev_defensive_ml.md) | Loss per unit falls in 4 of 27 combinations |
| [Withdraw quotes with poor predicted fills](../results/summary/dev_fill_gate.md) | All four settings miss the criteria set in advance. A model trained on shuffled labels sometimes does as well |

Two things explain this:

1. **Fills happen when the price jumps.** For a BTC quote placed an extra 2 bp from the mid, the fill is worth +2.0 bp a tenth of a second before it happens and −0.5 bp a tenth of a second after. The 2 bp fee comes on top.
2. **The forecast move is smaller than the fee.** It is typically 0.2 to 0.5 bp.

Reacting faster helps only slightly: deciding every 10 ms with 1 ms latency moves the loss per unit from 2.82 to 2.63 bp.

### Nor does it lower the cost of a necessary trade

A forecast too small to pay a fee might still help with a trade that has to happen anyway. This was tested in the full simulator: buy or sell 1,000 USDT within 30 seconds, at the lowest cost including fees.

| Cost in bp | BTC | ETH |
|---|---:|---:|
| Trade at once | 5.01 | 5.04 |
| Wait in the queue, no forecast | 2.93 | 2.94 |
| Wait in the queue, with LightGBM | 2.92 | 2.98 |
| Saving from LightGBM, 95% interval | 0.01 [−0.01, 0.02] | −0.04 [−0.12, 0.04] |

*One development day, 2,113 trades per symbol. Run `20261216T000513Z_execution-sim`; [full study](../results/summary/dev_execution_sim.md).*

Waiting in the queue cuts the cost by about 2.1 bp, but the forecast adds nothing measurable. An [earlier offline test](../results/summary/dev_execution_timing.md) had shown a saving of 0.4 to 0.6 bp. It compared the forecast only with trading at once, which is a much easier baseline.

### Where this leaves the question

A last idea, quoting far from the price and holding for minutes after a sharp move, [failed a cheaper offline check](../results/summary/dev_jump_reversal.md) and was not simulated. The search stopped there: trying more ideas on the same four days would eventually find one that works by chance.

### Volatility can be forecast better

How much prices will move is easier to predict than which way. It also matters to a market maker, since the Avellaneda-Stoikov spread depends on it. LightGBM was compared with HAR, the standard volatility model, on the next hour of BTC and ETH.

| 2024-01 to 2026-11 | BTC | ETH |
|---|---:|---:|
| Error of LightGBM against HAR | **−10.7%** | **−8.5%** |
| 95% interval | −12.5% to −9.0% | −10.4% to −6.7% |
| Against a linear model with the same inputs | −6.5% | −5.5% |

*Error is QLIKE, the usual measure for volatility. Run `20261216T132625Z_volatility-final`, run once under a rule committed before the data was downloaded; [full study](../results/summary/final_volatility.md).*

LightGBM was better for both coins in all three years. This is a better forecast, not a trading profit: it has not been used in the strategy.

### Holding for days did not survive its final test

Fees matter less to a strategy that holds for a week. LightGBM ranked 40 coins each day, buying the top and selling the bottom. On 2022 and 2023 the net Sharpe ratio was 2.12. On 2024 to 2026 it was 0.42, with a 95% interval from −0.73 to 1.68, below simple momentum at 0.83. [The study](../results/summary/final_ranking.md) is reported in full, and no claim is made from it.

### Conclusion

A one-second price forecast can be accurate and still not pay. The move it predicts is smaller than the fee, and fills arrive just when the price jumps through the quote. The final test agrees with every development study on this. LightGBM did add value where the target is easier to predict: the size of future moves, not their direction.

## 8. Verification

| Check | Result |
|---|---|
| Order book against an independent `std::map` book | No mismatch at 112.4 million checkpoints over all 24 days |
| Converted data against the raw files, by a separate script | All 71,600,245 rows of one ETH day match |
| Optimised matching engine against the reference engine | 100 million random operations, no difference |
| Features against an independent Python version | All 25 columns identical over one real hour |
| Lookahead | Deleting, scrambling or inserting future events leaves earlier features unchanged |
| Forecast accuracy | Labels and top-level imbalance recomputed from raw events agree at 20,000 random times |
| Browser build against the native build | Identical results in every compared configuration |
| Automated tests | 167 C++ tests, also run under AddressSanitizer, and 259 Python tests |

A separate AI review agent also checked the design, execution model and statistics for lookahead, optimistic fills and leakage. The findings that mattered most were all fixed:

- The first design matched orders on local time, which would have hidden 3 to 14 ms of feed delay and made stale quotes look safer than they are. Matching uses exchange time.
- Some trades are already reflected in the book when they are replayed, so their volume would have been counted twice. Trades and book updates are reconciled.
- With a losing strategy, trading less raises the Sharpe ratio without any skill. Tuning therefore maximises profit, with a minimum number of fills.

## 9. Performance

The order book processes **135.2 million events per second**, measured over all 2.66 billion events.

| Component | Before | After |
|---|---:|---:|
| Order-book replay, two days | 10.4M events/s | 145.5M events/s |
| Matching engine, BTC order flow | 2.9M operations/s | 19.6M operations/s |
| Matching engine, ETH order flow | 3.0M operations/s | 21.9M operations/s |
| Slowest 1% of BTC order cancels | 1,753 ns or more | 441 ns or more |
| Full backtest of one BTC day | 49.3 s | 12.2 s |
| Memory for that backtest | 2,715 MiB | 141 MiB |

*Medians on an idle AMD Ryzen AI 9 HX 370. For the book and the matching engine, "before" is a plain version built on standard containers. Method and all figures: [benchmarks](../results/summary/benchmarks.md).*

The largest gains came from memory layout:

- **Order lookup.** The first hash scattered consecutive order numbers across a 128 MB table. Keeping neighbours together more than doubled the speed on BTC flow.
- **Level lookup.** A hash table slowed down as prices spread over the day. A paged array replaced it.
- **Streaming.** Events are read in 512 KiB chunks instead of loading the whole day.

Every optimisation had to reproduce the previous results exactly.

## 10. Limitations

- **Few days.** There is one day per month, from one venue, for two symbols. Confidence intervals are wide.
- **Queues are inferred.** The data gives the size of each level, not individual orders, so queue position is an estimate.
- **Almost no market impact.** Other traders do not react to our orders. This is reasonable only for small orders.
- **Feed gaps are treated kindly.** Orders are cancelled at the start of a gap, which a live system could not do.
- **Development days were reused.** Their results are suitable for rejecting ideas, not for proving them.

## 11. Design decisions

| Decision | Alternative | Reason |
|---|---|---|
| Orders join real queues in a matching engine | A formula for queue position | Partial fills and queue priority follow from the matching rules |
| Decide on local time, match on exchange time | One clock | One clock hides the feed delay |
| Machine learning only for prediction | Learn the whole quoting policy | Risk control stays transparent, and switching the model off gives the baseline |
| LightGBM, with a linear model for comparison | Deep learning on raw book data | Fast to train, and the comparison shows what the trees add |
| Tune on profit with a minimum number of fills | Tune on Sharpe ratio | Sharpe rewards a losing strategy for not trading |
| Test-day rules enforced in code | A written rule | An accidental run cannot happen unnoticed |
| Browser demo on a synthetic market | Publish a slice of real data | The data licence does not allow redistribution |

## 12. Reproducing the work

Build and data commands are in the [README](../README.md#quickstart-windows). Each run writes its configuration, code version and input hashes to its own folder. The studies are in `scripts/`, and each note in [`results/summary/`](../results/summary/) names its script and run ID.

## References

- Albers, J., Cucuringu, M., Howison, S. and Shestopaloff, A. (2025). The market maker's dilemma: navigating the fill probability vs. post-fill returns trade-off. [arXiv:2502.18625](https://arxiv.org/abs/2502.18625).
- Avellaneda, M. and Stoikov, S. (2008). High-frequency trading in a limit order book. *Quantitative Finance* 8(3).
- Cont, R., Kukanov, A. and Stoikov, S. (2014). The price impact of order book events. *Journal of Financial Econometrics* 12(1).
- Politis, D. and Romano, J. (1994). The stationary bootstrap. *JASA* 89(428).

The [research note](RESEARCH.md#8-references) has the full list.
