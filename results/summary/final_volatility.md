# Volatility forecast: confirmed on 2024 to 2026

**LightGBM forecasts the next hour's volatility better than the standard model (HAR) for BTC and ETH.** Its error is 10.7% lower for BTC and 8.5% lower for ETH on 35 months that were not used in development.

Run `20261216T132625Z_volatility-final`, code `902988e`, `scripts/volatility_study.py --final`. Run once.

| 2024-01 to 2026-11, hourly | BTC | ETH |
|---|---:|---:|
| Hours forecast | 25,559 | 25,559 |
| Error of HAR (QLIKE) | 0.403 | 0.444 |
| Error of a linear model with LightGBM's inputs | 0.385 | 0.429 |
| Error of LightGBM | **0.360** | **0.406** |
| LightGBM against HAR | **−10.7%** | **−8.5%** |
| 95% interval | −12.5% to −9.0% | −10.4% to −6.7% |
| LightGBM against the linear model with the same inputs | −6.5% | −5.5% |
| 95% interval | −7.9% to −5.2% | −7.0% to −4.1% |
| R² of log variance, HAR and LightGBM | 0.586, 0.627 | 0.528, 0.562 |

| LightGBM against HAR, by year | BTC | ETH |
|---|---:|---:|
| 2024 | −9.0% | −8.5% |
| 2025 | −11.0% | −7.4% |
| 2026 (to November) | −11.9% | −9.6% |

## Method

- **Target.** Realised variance of the next hour: the sum of its twelve squared 5-minute returns. Binance perpetual futures, public 1-minute history.
- **HAR.** Least squares on the average log variance of the last 1, 6, 24 and 168 hours, with hour-of-day and weekend terms.
- **LightGBM.** The same inputs plus volume, trade count, share of buying, price range and the other coin. One fixed set of hyperparameters, never tuned.
- **Both models** are refitted every quarter on all earlier data and corrected for bias in the same way, from errors on held-out days.
- **QLIKE** is the usual error measure for volatility; lower is better. Intervals are from a bootstrap of 20-day blocks.

## Rule fixed in advance

LightGBM must have the lower error for both coins in every year, with a 95% interval that excludes zero for both. The rule was committed (`e1aa1c7`) before any data after 2023 was downloaded.

On the development period, 2022 and 2023, the reductions were 5.7% and 4.7% (`20261216T125246Z_volatility`). A first run had shown 7.6% and 7.5%, but HAR was then corrected for bias less favourably than LightGBM. That was fixed before the final test.

## Limits

- This is a better forecast, not a trading profit. It has not been used in the market-making strategy.
- About 40% of the gain over HAR comes from the extra inputs, since a linear model with them also improves on HAR.
- Two coins on one exchange. Their errors are related, so they are not two independent confirmations.
- It is one of two studies tested on this period. The other, [a ranking strategy](final_ranking.md), failed.
