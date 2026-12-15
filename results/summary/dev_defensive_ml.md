# Development study: using the signal only to withdraw the threatened quote

Run `20261215T174744Z_defensive-ml` (`scripts/defensive_ml_study.py`, 108 full-day runs, 0 failed), against the alpha = 0 runs of `20261215T153648Z_ml-first-look`. Development days 2025-02-01 (used for early stopping) and 2025-03-01, BTCUSDT and ETHUSDT. No test day was used.

The forecast does not move the quotes. It widens only the side it threatens, by beta times the forecast. Grid: beta 2, 10, 50; horizon 1, 5, 30 s; extra half-spread 1, 2, 3 bp.

**Criteria set before the run:** on 2025-03-01 the loss must fall for both symbols, and the loss per unit traded must fall too, in a consistent pattern. Trading less is not enough.

**Result: failed.** Both symbols together, 2025-03-01, net and 1 s adverse selection in bp of notional:

| Extra, bp | Setting | Net, USDT | Fills | Net, bp | Adverse, bp |
|---|---|---|---|---|---|
| 1 | no signal | -1,919 | 14,257 | -2.90 | -1.40 |
| 1 | 5 s, beta 50 | -660 | 4,603 | -3.03 | -1.64 |
| 1 | 30 s, beta 50 | -617 | 4,583 | -2.86 | -1.57 |
| 2 | no signal | -408 | 2,423 | -2.95 | -1.99 |
| 2 | 5 s, beta 50 | -173 | 1,121 | -2.85 | -2.23 |
| 2 | 30 s, beta 50 | -144 | 1,078 | -2.60 | -2.22 |
| 3 | no signal | -249 | 932 | -4.50 | -2.42 |
| 3 | 5 s, beta 50 | -128 | 404 | -5.73 | -2.65 |
| 3 | 30 s, beta 50 | -95 | 438 | -4.05 | -2.48 |

1. The total loss falls in nearly every cell, by up to 76% (BTC, 2 bp, 30 s, beta 50), because far fewer orders fill.
2. The loss per unit traded falls in 4 of the 27 combinations on 2025-03-01, and adverse selection per unit is worse in 26 of 27. The fills that remain are no better than those avoided.
3. 30 s with beta 50 is slightly better per unit at every width, but not for BTC on 2025-02-01 at 2 and 3 bp. One of 27 settings on two days is not evidence.
