# Development study: can losing fills be recognised before they happen?

Run `20261215T220321Z_fill-quality` (`scripts/fill_quality_study.py`). The fills of the plain AS runs in `20261215T133048Z_tune-as1` (extra half-spread 0.5 to 3 bp, gamma 0.1) are labelled with what they earned after H seconds: entry at our price, exit at the mid, less the 2 bp maker fee. LightGBM is trained on the fills of earlier development days and ranks those of a later one. Features are from at least 200 ms before the fill. Development days only; no test day was used.

Mean net result per fill in bp, all four widths together, H = 60 s (95% interval from 10-minute blocks):

| Trained on | Ranked day | Symbol | All fills | Best-ranked 20% | Worst-ranked 20% |
|---|---|---|---|---|---|
| 2 days | 2025-02-01 | BTC | -2.76 [-3.0, -2.6] | -1.73 [-2.3, -1.2] | -3.37 [-3.9, -2.8] |
| 3 days | 2025-03-01 | BTC | -2.90 [-3.0, -2.8] | -2.62 [-3.1, -2.1] | -3.13 [-3.7, -2.5] |
| 2 days | 2025-02-01 | ETH | -2.87 [-3.1, -2.7] | -2.08 [-2.7, -1.5] | -3.18 [-3.8, -2.6] |
| 3 days | 2025-03-01 | ETH | -2.78 [-3.0, -2.6] | -1.89 [-2.6, -1.2] | -3.45 [-4.2, -2.7] |

1. **The ranking carries some information.** At 60 s the best-ranked fifth beats the average in 19 of 20 width, symbol and day cells (18 of 20 at 10 s). At 1 s there is almost no gain.
2. **It is not enough to be profitable at a 2 bp fee.** The best-ranked fifth still loses in all four rows.
3. At 300 s the gains look larger, but the intervals are several bp wide.

**Limits.** This is exploratory: many horizons, widths and cut-offs were looked at, and cells share days and fills. The exit at the mid is free, so a real exit would cost more. Declining fills changes which later ones occur, so only a simulation can confirm a gain.
