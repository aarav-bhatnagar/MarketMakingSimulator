# Development study: using the forecast to time a trade that must be made anyway

Run `20261215T234755Z_execution-timing` (`scripts/execution_timing_study.py`). Development days only; no test day was used.

A small order to buy, and one to sell, arrives every 60 s and must be done within a deadline by crossing the spread. The rule trades as soon as the forecast says the price is about to move against it, and otherwise waits. The baseline trades at once. The threshold is chosen on 2025-02-01 and used unchanged on 2025-03-01. Execution is one 100 ms row after the decision. Figures are for 2025-03-01, 1,409 arrivals per symbol; intervals are 95%, from 10-minute blocks.

| Symbol | Deadline | Saved, LightGBM 1 s | Saved, imbalance only | Saved, forecast shifted by two hours |
|---|---|---|---|---|
| BTC | 10 s | 0.44 bp [0.40, 0.49] | 0.46 bp [0.41, 0.51] | -0.02 bp [-0.06, 0.03] |
| BTC | 30 s | 0.61 bp [0.54, 0.68] | 0.61 bp [0.55, 0.69] | -0.05 bp [-0.11, 0.02] |
| ETH | 10 s | 0.40 bp [0.36, 0.44] | 0.40 bp [0.36, 0.45] | 0.02 bp [-0.03, 0.07] |
| ETH | 30 s | 0.44 bp [0.39, 0.49] | 0.43 bp [0.38, 0.50] | 0.03 bp [-0.11, 0.16] |

With a 5 bp taker fee the baseline costs about 5.0 bp, so at 30 s the saving is about 12% (BTC) and 9% (ETH) of the total cost.

1. The saving has the same sign on both days, both symbols and all deadlines, and vanishes when the forecast is misaligned in time.
2. **LightGBM adds nothing over top-of-book imbalance alone here.**
3. It fades with delay. At 30 s, 0.2 s of extra delay lowers it to 0.46 (BTC) and 0.26 bp (ETH); 0.9 s to 0.23 and 0.02 bp.

**Limits.** Two days, both seen before during development. Orders are assumed small enough to fill at the best price with no impact. The baseline is simple: an order resting at the maker fee may be much cheaper than either arm, and must be compared in the full simulator before any claim.

## Why the market-making strategies lose

Run `20261215T234335Z_diagnose-losses` (`scripts/diagnose_losses.py`). Against the mid and before fees, a BTC fill at 2 bp extra half-spread is worth +2.0 bp about 0.1 s before it happens, -0.5 bp 0.1 s after and -0.9 bp 1 s after: the quote fills when the price jumps through it. Albers et al. (2025, arXiv 2502.18625) report about -0.8 bp at 5 s for real top-of-book orders on the same Binance BTC contract.

**Reaction speed is not the main cause.** Run `20261215T234438Z_reaction-speed` (`scripts/reaction_speed_study.py`, 32 runs of plain AS, 2025-02-01 and 2025-03-01). Net per unit traded in bp, both symbols and days together:

| Extra half-spread | 100 ms decisions, 5 ms latency | 10 ms, 5 ms | 10 ms, 1 ms |
|---|---|---|---|
| 1 bp | -2.82 | -2.71 | -2.63 |
| 2 bp | -2.86 | -2.64 | -2.55 |

Adverse selection after 1 s hardly changes; the small gain is in the spread earned. It is not uniform: for BTC on 2025-02-01 at 2 bp the faster settings lose more per unit.
