# Ranking 40 coins by the coming week: not confirmed

**The strategy passed on 2022 and 2023 and failed on 2024 to 2026.** No claim is made from it.

The idea was to escape fees by holding for days instead of seconds. Each day LightGBM ranks the 40 most traded Binance perpetuals by expected return over the next week. The portfolio buys the top and sells the bottom in equal amounts, and pays a 5 bp fee, 3 bp slippage and the actual funding payments.

| Net Sharpe ratio | Development, 2022 to 2023 | Final test, 2024-01 to 2026-11 |
|---|---:|---:|
| LightGBM | 2.12 [0.61, 3.61] | **0.42 [−0.73, 1.68]** |
| Linear model, same inputs | 0.81 [−0.57, 2.11] | 0.25 [−0.84, 1.42] |
| Momentum, no model | 0.20 [−1.10, 1.55] | 0.83 [−0.18, 1.80] |
| LightGBM, shuffled labels, five runs | −0.63 to 0.19 | −0.56 to 1.38 |
| LightGBM minus linear | 1.31 [0.46, 2.14] | 0.17 [−0.50, 0.82] |

*Brackets are 95% intervals from a bootstrap of 20-day blocks. Runs `20261216T125137Z_daily-ml` and `20261216T132602Z_daily-ml-final` (code `902988e`, `scripts/daily_ml_study.py`). The final test was run once.*

## Rule fixed in advance

The interval of LightGBM's Sharpe ratio had to be above zero, so did the interval of its difference from the linear model, and it had to beat momentum. All three failed. The rule was committed (`e1aa1c7`) before any data after 2023 was downloaded.

## What happened

- **The ranking still had some skill.** Its daily rank correlation with the realised ranking was 0.077, against 0.092 in development.
- **It did not become profit.** Before funding and trading costs the Sharpe ratio was 1.12. Funding took 10.2% a year and trading 4.0%, which left 8.4%.
- **2026 lost money** (−14.4%), after gains of 14.0% in 2024 and 25.0% in 2025.
- **Luck is large.** One model trained on shuffled labels reached 1.38. A backtest of two or three years cannot separate a Sharpe ratio of this size from chance.

Contracts on stocks and metals are excluded, delisted coins are included, and a ticker reused for another token is treated as a new contract.
