# Development comparison: AS with and without the LightGBM signal

Run `20261215T153648Z_ml-first-look` (`scripts/ml_first_look.py`, 100 full-day runs, 0 failed). Symbols BTCUSDT and ETHUSDT; development days 2025-02-01 and 2025-03-01. Both days informed earlier choices (the first was used for early stopping), so this is not an out-of-sample result. No test day was used.

The signal (1 s horizon) shifts the reservation price by alpha times the forecast. Risk aversion is 0.1 per bp, maker fee 2 bp. Values are summed over both symbols and both days. Net per unit traded divides net PnL by notional, with notional inferred from maker fees.

| Extra half-spread, bp | alpha | Net, USDT | Fills | Net per unit traded, bp | 1 s adverse selection, bp |
|---|---|---|---|---|---|
| 0 | 0 | -30,911 | 355,991 | -2.85 | -0.93 |
| 0 | 1 | -23,925 | 246,625 | -2.83 | -0.94 |
| 0 | 4 | -19,186 | 189,692 | -2.84 | -0.89 |
| 1 | 0 | -2,977 | 22,819 | -2.82 | -1.34 |
| 1 | 0.5 | -2,773 | 20,102 | -2.87 | -1.37 |
| 1 | 1 | -2,812 | 21,170 | -2.85 | -1.33 |
| 1 | 4 | -6,959 | 63,589 | -2.80 | -0.95 |
| 2 | 0 | -638 | 4,140 | -2.86 | -1.88 |
| 2 | 0.5 | -628 | 4,164 | -2.89 | -1.89 |
| 2 | 1 | -701 | 4,222 | -3.08 | -1.89 |
| 3 | 0 | -336 | 1,581 | -3.69 | -2.36 |
| 3 | 0.5 | -317 | 1,660 | -3.41 | -2.24 |
| 3 | 1 | -358 | 1,685 | -3.78 | -2.28 |

Findings:

1. Used this way, the signal does not improve the strategy. With tight quotes it cuts the total loss by up to 38% (0 bp, alpha 4), but only by trading less: the loss per unit traded does not change.
2. At 2 and 3 bp, small alpha gives changes of either sign across symbols and days. At alpha 4 the strategy trades three to five times as much and loses more.
3. Adverse selection per unit traded falls only at large alpha, where spread capture falls and volume rises.
4. At 5 bp some cells improve, but most BTC cells have under 100 fills and the symbols and days disagree.

The signal forecasts the next second well (IC about 0.45 for BTC), but shifting both quotes by it does not recover the 2 bp fee. The next study uses it defensively: alpha = 0, and only the threatened side is widened.
