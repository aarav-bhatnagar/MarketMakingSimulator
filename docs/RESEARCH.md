# Research Note: Machine-Learned Order-Book Signals for Market Making

> This note covers the research side of the project. It sets out the problem, the weaknesses of existing approaches, the hypothesis we test, exactly where machine learning is used, and how LightGBM works and why it was chosen. For engineering and results, see [PROJECT.md](PROJECT.md). The exact formulas and protocol are in [SPEC.md](../SPEC.md) §6–§8.

## Contents
1. [The market-making problem](#1-the-market-making-problem)
2. [Issues with current strategies and backtests](#2-issues-with-current-strategies-and-backtests)
3. [Purpose and hypothesis](#3-purpose-and-hypothesis)
4. [Where machine learning is applied, and where it is not](#4-where-machine-learning-is-applied-and-where-it-is-not)
5. [LightGBM: what it is and how we use it](#5-lightgbm-what-it-is-and-how-we-use-it)
6. [How we judge whether ML helped](#6-how-we-judge-whether-ml-helped)
7. [Expected difficulties](#7-expected-difficulties)
8. [References](#8-references)

---

## 1. The market-making problem

A market maker continuously posts a **bid**, an offer to buy slightly below the current price, and an **ask**, an offer to sell slightly above it. When both get filled, it earns the gap between them, the *spread*. On a liquid crypto perpetual like BTCUSDT, that spread is a single tick, so profits come from very many small trades.

Three forces eat into that profit:

| Risk | What happens | Example |
|---|---|---|
| **Inventory risk** | Fills on one side pile up a position, and the price moves against it. | Our bid fills five times in a falling market. We are now long and losing money. |
| **Adverse selection** | We get filled *because* the price is about to move through our quote. Informed or faster traders pick off stale quotes. | A large buyer sweeps the ask. Our ask fills just before the mid jumps up, so we sold too cheaply. |
| **Costs** | Exchange fees, and the latency between seeing the market and our orders arriving. | A 2 bp maker fee on BTC is comparable to the whole one-tick spread. |

A good strategy must decide at every moment **where to place quotes** (how far from mid, and skewed towards which side) and **when to step back**.

## 2. Issues with current strategies and backtests

### 2.1 The Avellaneda-Stoikov model and its blind spots

The Avellaneda–Stoikov (AS) model (2008) is the standard academic starting point, and our baseline. It solves the inventory problem elegantly. It quotes around a **reservation price** `r = s − q·γ·σ²·τ`, which shifts both quotes away from the side that would grow our position, and it sets an optimal spread from risk aversion γ and fill sensitivity k.

But it rests on assumptions that real order books break:

1. **The mid-price is a martingale (pure random walk).** AS assumes the next price move is unpredictable, so the quotes are centred on inventory alone. In reality, order-book state predicts the next few seconds measurably. When the bid side is much heavier than the ask, the next move is more likely up (Cont et al. 2014; Gould & Bonart 2016). An AS quoter ignores this, so it **systematically quotes on the wrong side of predictable moves**. That is exactly adverse selection.
2. **Fills are a Poisson process whose rate depends only on distance from mid**, `λ(δ) = A·e^{−kδ}`. Real fills cluster and depend on queue position, flow and volatility regimes.
3. **Constant volatility σ.** Crypto volatility changes by an order of magnitude within a day.
4. **No latency, no fees, continuous prices.** Real quotes sit on a tick grid, cost fees, and arrive milliseconds late.

Fixed-spread heuristics ("quote ±n ticks, flatten at a limit"), common in practice, share flaw 1 and do even less about inventory.

### 2.2 Backtests that flatter market making

Even a good strategy idea is often evaluated with a simulator that makes it look better than it is:

- **Instant, front-of-queue fills.** These assume our order fills as soon as the price touches it. In reality we join the back of the queue and only fill after the volume ahead of us trades. Touch-fill backtests overstate fills on good trades and understate adverse selection.
- **Zero latency.** Quotes are updated with information the strategy could not yet have.
- **Ignoring fees.** On a one-tick spread, fees can be the difference between profit and loss.
- **Lookahead and leakage.** Signals are built with future data, or parameters are tuned on the same period used for reporting.
- **Point estimates without uncertainty.** A Sharpe ratio from a few days of data is very noisy. Reporting it without a confidence interval invites over-interpretation.

**This project's simulator is built to avoid each of these**: queue-aware fills, modelled latency, real fees, walk-forward evaluation, and bootstrap CIs (SPEC §5, §7, §8).

## 3. Purpose and hypothesis

**Purpose.** Fix AS's biggest blind spot, the martingale assumption, by giving the quoter a **learned short-horizon forecast of the mid-price**. Then measure honestly whether that improves risk-adjusted profit after realistic costs.

**Hypothesis (H1).** A LightGBM model trained on order-book features predicts the forward mid-price return over a short horizon (h = 1 s, also 5 s) well enough that shifting AS's reservation price by the forecast reduces adverse selection. The result is **higher out-of-sample net Sharpe** than the same AS quoter without the signal.

**Null (H0).** The forecast adds nothing after latency and fees. ΔSharpe's 95% CI includes 0.

Both outcomes are informative, and we report whichever the data supports. A clean negative result, such as "the signal is real but too small to survive 5 ms latency and 2 bp fees", is a legitimate finding.

**Outcome.** H1 is not supported. On eight unseen dates the forecast stayed accurate (average rank correlation 0.42 for BTC and 0.39 for ETH), but the net Sharpe ratio was 10.1 lower with it, 95% interval 3.2 to 17.0 lower, and both versions lost money. A separate study confirmed that LightGBM forecasts the next hour's volatility better than the standard HAR model. See [the findings](PROJECT.md#7-findings).

## 4. Where machine learning is applied, and where it is not

In the main design, ML is used in **exactly one place**: predicting the short-horizon mid-price move. Everything else stays model-based and transparent. Development studies also tried other uses, such as predicting which fills would lose money.

```
 order book + trades ──> features (C++) ──> LightGBM ──> ŝ = predicted mid return over h
                                                          │
 inventory q, volatility σ ──> AS reservation price r ────┼──> r' = r + α·ŝ·s ──> bid/ask = r' ± δ/2
                                                          └──> (optional) widen the side ŝ points against
```

| Component | Approach | Why not ML |
|---|---|---|
| **Mid-price forecast ŝ** | **LightGBM** | This is the part AS assumes is unpredictable. It is where data can add the most. |
| Inventory control | AS closed form (γ, σ, τ) | Has a well-understood optimum. A learned controller would be harder to trust and to audit. |
| Spread width | AS closed form + calibrated k | Same reason. |
| Signal strength α, spread skew β | Grid search on validation days | Only one or two numbers. Simple tuning avoids overfitting. |
| Execution and fill model | Deterministic simulator | This is the measuring instrument, not part of the strategy. |

**How the forecast changes behaviour.** If the model predicts the mid will rise, `r'` moves up, and both quotes shift up:

- the **ask** moves away, so we are less likely to sell just before a rise (less adverse selection);
- the **bid** moves closer, so we are more likely to buy before the rise.

α controls how much we trust the forecast. α = 0 recovers plain AS exactly, so the comparison is clean.

### 4.1 Features (inputs to the model)

All features are computed in C++ from information available at that moment. The exact definitions are in SPEC §6.1.

| Family | Features | Intuition |
|---|---|---|
| Order-book imbalance | OBI over the top 1, 3, 5 and 10 levels | More resting bids than asks means buying pressure, so up-moves are more likely |
| Microprice | microprice − mid | An imbalance-weighted "fair" price; its gap from mid hints at the next move |
| Order-flow imbalance | OFI over 100 ms, 1 s, 5 s | Net liquidity added or removed at the best quotes: the *change* in pressure |
| Trade flow | signed-volume imbalance over 1 s, 5 s, 30 s; trade rate | Aggressive buyers vs sellers right now |
| State | spread, realized volatility, recent returns, time of day | Context: the same imbalance means different things in calm vs volatile markets |

### 4.2 Label (what the model predicts)

The label is the forward log-return of the mid-price from `t` to `t + h`, with h = 1 s by default and 5 s as an ablation. Samples whose horizon crosses the end of the day are dropped. The horizon is chosen to be long enough to outlast our ~5 ms order latency, and short enough that order-book state still carries information.

## 5. LightGBM: what it is and how we use it

### 5.1 What it is

**LightGBM** (Ke et al., 2017, Microsoft) is a fast implementation of **gradient-boosted decision trees (GBDT)**.

- **Decision tree.** A tree splits the data with simple if/else questions, such as "is OBI₁ > 0.3?" and then "is spread ≤ 1 tick?". Each leaf holds a prediction. One tree is a weak model.
- **Boosting.** Trees are added **one at a time, each fitted to the errors (residuals) of all the trees before it**. With hundreds of small trees, each correcting what the ensemble still gets wrong, the model captures complex, nonlinear patterns. A *learning rate* shrinks each tree's contribution so that no single tree dominates.

LightGBM adds several engineering ideas that make this fast on millions of rows:

- **Histogram-based splits.** Each feature is bucketed into at most `max_bin` bins (e.g. 255). Split search scans bins instead of every value, which is much faster and less memory-hungry.
- **Leaf-wise growth.** It grows the leaf that most reduces the error, instead of a whole level at a time. This gives more accuracy per tree. It is limited by `num_leaves` and `min_data_in_leaf` to avoid overfitting.
- **GOSS and EFB.** Gradient-based One-Side Sampling and Exclusive Feature Bundling skip low-information rows and bundle sparse features, to speed up training further.

### 5.2 Why LightGBM for this problem

| Need | How LightGBM meets it |
|---|---|
| **Nonlinear interactions.** Imbalance matters more when the spread is one tick and volatility is low. | Trees capture interactions naturally, without hand-crafted cross-terms. |
| **Features on very different scales** (ratios, tick counts, volatilities) | Tree splits don't need normalization, so there is one less source of leakage. |
| **Millions of training rows** (100 ms samples × 24 h × many days) | Trains in seconds on CPU: 2M rows × 30 features × 200 rounds in 8.8 s on this machine. |
| **Low signal-to-noise, so overfitting is a risk** | Strong regularization (`min_data_in_leaf`, `feature_fraction`, `bagging_fraction`, L1/L2), plus early stopping on a separate validation day. |
| **Interpretability** | Feature importance (gain) and SHAP values show *which* book features drive the forecast. |
| **Reproducibility** | `deterministic=true`, fixed seed and fixed thread count give bit-identical models. |

**Alternatives considered:**
- **Linear regression on the same features.** We keep this as an **ablation baseline** to show whether trees add value beyond linear imbalance effects.
- **Deep learning on raw book snapshots** (e.g. DeepLOB, Zhang et al. 2019). Usually more data-hungry, slower to train and to run, and harder to interpret. Out of scope; listed as future work.

### 5.3 How we use it (pipeline)

1. **Build the dataset.** `featdump.exe` writes the feature matrix on a 100 ms grid for each day, and Python adds the forward-return label.
2. **Train (walk-forward).** For each test day `d_i`:
   - train on days `d_1 … d_{i−2}`;
   - use day `d_{i−1}` for early stopping and to choose hyperparameters and α;
   - the test day is not used.
3. **Model settings.**
   - Objective: regression (L2; Huber as an ablation, since it is robust to jump outliers).
   - Tuned on validation: `num_leaves`, `learning_rate`, `min_data_in_leaf`, `feature_fraction`, `bagging_fraction`, `lambda_l2`.
   - CPU, deterministic.
4. **Predict.** Predict on the test day and write the predictions as a timestamped `.sig` stream.
5. **Backtest.** `mmsim.exe` reads the stream and only lets the strategy use each prediction after a modelled inference latency. The test day is backtested **once**.

## 6. How we judge whether ML helped

Two levels of evaluation, because a good forecast does not guarantee profit:

1. **Statistical:** is the forecast informative?
   - Out-of-sample information coefficient (Spearman correlation of ŝ with the realized return);
   - R²;
   - directional hit rate per fold.
2. **Economic:** does it make money after costs?
   - Out-of-sample net Sharpe of AS vs AS+ML;
   - a **paired stationary-bootstrap 95% CI on ΔSharpe**;
   - PnL, adverse selection (mid move after our fills) and inventory statistics.

**Ablations** separate *why* a result happens:
- horizon h = 1 s vs 5 s;
- OBI-only vs full features;
- **linear model vs LightGBM**;
- reservation-shift only vs + spread skew;
- fee and latency scenarios, to show where the edge disappears.

## 7. Expected difficulties

- **Low signal-to-noise.** Short-horizon returns are mostly noise. An R² of a few percent would already be typical and potentially useful.
- **Signal decay vs latency.** The information in the book fades in milliseconds to seconds. If our latency is close to the forecast horizon, the edge disappears. The latency sweep measures this.
- **Non-stationarity.** Relationships drift across months and regimes. Walk-forward retraining and non-contiguous monthly test days expose this rather than hiding it.
- **Costs.** On a one-tick spread, a 2 bp maker fee may exceed the gross edge. The fee scenarios (base tier vs zero vs rebate) show how cost-sensitive the result is.

## 8. References

- Avellaneda, M. & Stoikov, S. (2008). High-frequency trading in a limit order book. *Quantitative Finance* 8(3).
- Guéant, O., Lehalle, C.-A. & Fernandez-Tapia, J. (2013). Dealing with the inventory risk. *Mathematics and Financial Economics* 7.
- Cont, R., Kukanov, A. & Stoikov, S. (2014). The price impact of order book events. *Journal of Financial Econometrics* 12(1).
- Gould, M. & Bonart, J. (2016). Queue imbalance as a one-tick-ahead price predictor in a limit order book. *Market Microstructure and Liquidity* 2(2).
- Stoikov, S. (2018). The micro-price. *Quantitative Finance* 18(12).
- Ke, G. et al. (2017). LightGBM: A highly efficient gradient boosting decision tree. *NeurIPS 30*.
- Zhang, Z., Zohren, S. & Roberts, S. (2019). DeepLOB: Deep convolutional neural networks for limit order books. *IEEE Transactions on Signal Processing* 67(11).
- Politis, D. & Romano, J. (1994). The stationary bootstrap. *JASA* 89(428).
