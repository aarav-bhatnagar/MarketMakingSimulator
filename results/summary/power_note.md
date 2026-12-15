# What eight test dates could detect (2026-12-15): development days only

Source: run `20261215T133048Z_tune-as1` (AS only, d1-d4), `scripts/power_note.py`.
The daily difference between two AS settings stands in for AS+ML minus AS. It covers the 171 pairs of the 19 settings with
2, 3 or 5 bp extra half-spread, the widths that one-day tuning chose on these days.

| BTC and ETH averaged per date | 10% of pairs | Median pair | 90% of pairs |
|---|---:|---:|---:|
| SD of the daily net PnL difference (USDT per symbol-day) | 9 | 36 | 82 |
| **Smallest PnL difference found** (USDT per symbol-day) | 10 | **39** | 87 |
| Standard error of the Sharpe difference, 8 dates | 2.9 | 5.1 | 6.2 |
| **Smallest Sharpe difference found** (annualised) | 8 | **14** | 17 |

"Found" means 80% power. PnL: exact one-sided Wilcoxon test at 5% on 8 dates, which needs 1.06 SD. Sharpe: the 95%
block-bootstrap interval, 2.8 standard errors, with the error of 4 dates scaled by the square root of 4/8.

**Reading.** These settings lost a median of 30 USDT per symbol-day. An improvement would have to be about as
large as the whole loss to be found reliably. The Sharpe difference needed, 14, is nearly as large as the median Sharpe
ratio itself (-17). "No evidence of improvement" will therefore not mean "no improvement".

**Limits.**
- An SD from 4 dates is itself uncertain by a factor of 0.6 to 3.7.
- AS+ML that stays close to AS gives a smaller SD and more power; one that trades differently gives less.
- The headline claim needs both tests to agree, so its power is at most that of the weaker one.
- Daily differences are assumed normal and independent.
