# Development study: quotes far from the price, held for minutes

Run `20261216T030907Z_jump-reversal` (`scripts/jump_reversal_study.py`). An offline check on the four development days; no test day and no simulation was used.

**Idea.** A quote 5 to 30 bp from the mid is filled only by a sharp move. If the price then recovers over several minutes, the gain could exceed the fees. A fill needs the mid to trade through the quote. The position is valued at the mid after 1 to 30 minutes, less at best 4 bp of fees.

**Rule set before the run.** Continue to a simulation only if one combination of distance, holding time and refresh time earns more than the fees on both symbols, with the 95% interval above zero and at least three of four days positive.

**Result: failed.** None of the 84 combinations with at least 10 fills meets the rule, even for one symbol.

| Distance | BTC fills | BTC gross, bp | ETH fills | ETH gross, bp |
|---|---:|---:|---:|---:|
| 5 bp | 366 | -0.03 | 709 | 0.43 |
| 10 bp | 92 | 0.55 | 255 | 0.25 |
| 15 bp | 40 | 0.12 | 106 | 0.65 |
| 20 bp | 33 | 5.96 | 75 | 1.86 |
| 30 bp | too few | | 37 | 2.96 |

*Averages over holding and refresh times; fills are for all four days together.*

The best single case, BTC at 20 bp held for 30 minutes, earns 12 bp before fees, but from 25 fills, with an interval of 2.8 to 20.7 bp. It is the best of 84 and has no counterpart on ETH. Four days hold too few large moves to test this idea; it would need months of data.
