# Development-day tuning, AS only (2026-12-15): DEV DAYS ONLY, not a test result

Run ID `20261215T133048Z_tune-as1`: 33 settings x 4 days (d1-d4: 2024-12-01, 2025-01-01, 2025-02-01,
2025-03-01) x BTCUSDT and ETHUSDT = 264 full-day runs, none failed. Base fees (maker 2 bp, taker 5 bp), 5 ms
latency, and the fill model of `configs/as_default.json` are unchanged. The `mmsim.exe` copy has SHA-256
`660b8c3bb061...` and was built from `0da2c8c`; the tree was flagged dirty because `tune.py` was not yet committed.

    python -m mmml.tune run --study as1      # PYTHONPATH=python; add --resume DIR to continue
    python -m mmml.tune report DIR

## Result

**No setting that meets the fill floor is profitable at base fees, on either symbol.** Widening cuts the loss by
about two orders of magnitude, mostly by trading less. A flat arm (no trading, 0 USDT) beats every eligible setting.

- **Best eligible setting (at least 100 fills on every day).** BTC: 2 bp extra, gamma 0.01, -35.6 USDT/day (days
  -194 to +63). ETH: 3 bp extra, gamma 0.1, 0.25 bp requote, -53.5 USDT/day (days -154 to +37).
- **Positive means are not evidence of an edge.** 15 of the 66 symbol-settings have a positive mean. All are at 5 or
  8 bp extra, and each has a day with 46 fills or fewer. The largest (BTC, 8 bp, gamma 0.01: +28.3 USDT/day, 4 of 4 days
  positive) rests on 19 fills a day and 27.1 USDT of inventory PnL, so it mainly reflects the direction of the price
  while a few positions were held.
- **Wider quotes do not escape adverse selection.** Between 0 and 3 bp extra, spread capture per notional rises from
  0.1-0.2 bp to 1.2-1.6 bp, but the 1 s adverse move rises with it. Spread capture plus adverse selection stays
  between -0.6 and -1.0 bp, so even a zero maker fee would not make the fills pay at the 1 s mark. After the
  2 bp fee, the 1 s margin is positive in one of the 66 (the BTC setting above, by 0.5 USDT/day).
- **Gamma.** Higher gamma narrows the spread across days and cuts fills. At 2-3 bp no value is best on both symbols.
- **Requote threshold and quote age.** 1 tick and 0.25 bp give nearly the same result. A 1 bp threshold is worse at
  1-2 bp extra (stale quotes are hit) and within the day-to-day spread at 3-5 bp. Raising the maximum age from 5 s to
  60 s changes little. These were one-factor checks at gamma 0.1.

![Net PnL per day against quote width on the four development days](../../docs/images/dev_tuning_as.png)

*Development days, AS only, base fees, gamma 0.1 per bp, 1-tick requote. Run `20261215T133048Z_tune-as1`.*

**Tune on one day, look at the next** (the walk-forward habit, floor of 100 fills on the tuning day):

| Symbol | Tuned on | Setting (extra, gamma, requote) | Net that day | Next day | Net next day | Fills next day |
|---|---|---|---:|---|---:|---:|
| BTC | 2024-12-01 | 3 bp, 0.1, 0.25 bp | 69.8 | 2025-01-01 | 32.5 | 84 |
| BTC | 2025-01-01 | 2 bp, 0.01, 1 tick | 22.4 | 2025-02-01 | -33.3 | 242 |
| BTC | 2025-02-01 | 3 bp, 0.1, 1 bp | -3.8 | 2025-03-01 | -104.3 | 275 |
| ETH | 2024-12-01 | 5 bp, 0.01, 1 tick | 103.0 | 2025-01-01 | 59.1 | 46 |
| ETH | 2025-01-01 | 3 bp, 0.01, 1 tick | 97.6 | 2025-02-01 | -72.9 | 483 |
| ETH | 2025-02-01 | 5 bp, 0.1, 1 bp | 0.4 | 2025-03-01 | -84.5 | 186 |

The chosen setting did worse on the next day in all six cases.

## How to read the numbers

- USDT, means of the four days. Net = spread capture + inventory - maker fees - end-of-day exit cost.
  Adverse selection is the mid move 1 s after the fill; it is already part of inventory and is not added again.
- Extra is added to each AS half-spread. The AS part is about 1/k: 0.18-0.23 bp on BTC and 0.24-0.37 bp on ETH.
- Extra, gamma and the requote threshold are set in bp and converted to ticks with the mid at the end of that day's
  warm-up, which is known before scoring starts. Gamma is per bp and per order unit.
- **Fill floor.** SPEC §8 requires a floor and gives no number. The harness uses 100 fills on every day. This was set
  before the grid ran but after two trial runs (BTC d1 at 3 bp, about 260 fills). On BTC a floor of 200 gives the same
  choice and a floor of 50 gives 3 bp, gamma 0.1, 0.25 bp requote (-2.4). On ETH a floor of 200 gives the same choice
  and a floor of 50 gives 3 bp, gamma 1 (-19.8), which the 100 floor excludes by 3 fills on one day.
- **Limits.** Four days per symbol, BTC and ETH share dates, and 33 settings were compared, so the best mean is
  flattered by selection. No significance is claimed. Fills of wide quotes are few and come during fast moves,
  where the execution model is least certain.

## Proposed pre-registration grid (a proposal, not frozen)

Both arms get **32 configurations per fold and symbol**, and both can widen. `check_grid_parity` in `tune.py` checks
the equal count, that both arms vary the width, and that every AS+ML setting at alpha = 0 is also an AS setting.

| Arm | Extra half-spread (bp) | Gamma (1/bp) | Alpha | Count |
|---|---|---|---|---:|
| AS | 0.5, 1, 1.25, 1.5, 1.75, 2, 2.25, 2.5, 2.75, 3, 3.5, 4, 4.5, 5, 6, 8 | 0.1, 1 | - | 16 x 2 = 32 |
| AS+ML | 1, 2, 3, 5 | 0.1, 1 | 0, 0.5, 1, 2 | 4 x 2 x 4 = 32 |

- Fixed: requote 1 tick, maximum age 5 s, no beta (the primary comparison has no spread skew), and a floor of 100 fills
  on the validation day for both arms.
- Gamma 0.01 is dropped to save budget: at 2 bp it is close to 0.1 on ETH and 20 USDT/day better on BTC, well inside
  the day-to-day spread.
- The alpha values are provisional. They need an AS+ML study on dev days before anything is frozen.
- Decide in advance what happens when the best validation PnL is negative. Proposed: still run the chosen setting, and
  report the flat arm next to it.
- Cost: 8 folds x 2 symbols x 64 = 1,024 validation runs, about 8 hours at this study's rate (264 runs in 119 minutes).

**Proposed SPEC §7 wording** (replaces the two grid sentences in "One model per fold"):

> Per fold, only early stopping and the strategy grids use `d_{i−1}`. Both arms get the same number of configurations,
> and both grids include the extra half-spread, so either arm can widen its quotes. AS+ML spends part of its budget on
> `α`; AS spends the same number on a finer grid of widths. Every AS+ML configuration with `α = 0` is also in the AS
> grid. `configs/prereg.json` lists both grids and their counts, and the harness refuses unequal counts.

In the same section, the "Validation" bullet should list the extra half-spread among the AS parameters.

**Proposed SPEC §8 addition:** "The minimum is 100 maker fills on the validation day, the same for every arm."

## Wanted changes in `cpp/` (not made)

*Update, 2026-12-15: items 1 and 2 were made after this study (SPEC §6 and §7.1), and SPEC §7 has the wording
proposed above. Item 3 is still open.*

Items 1 and 2 block the walk-forward, not this study. They come from reading SPEC §7.1 as of `635157c`; the new
binary was not run here.

1. **Validation grids on d5-d11.** From the second fold on, the validation day is an earlier fold's test day. The
   new guard accepts such a day only with the tuned fields of its own selection file, so a validation grid would be
   refused. It needs a validation mode, logged apart from the single test evaluation.
2. **Widening, gamma and the requote threshold in bp**, converted by `mmsim` at the end of the warm-up. The selection
   file holds ticks and is written before the test day runs, when that day's price is not known. The harness works
   around this on dev days with a 31-minute reference run.
3. **Several configurations per process on one loaded day.** Memory limited this study to about three runs at a time.

## All settings

### BTCUSDT

| Extra (bp) | gamma (1/bp) | Requote (bp) | Age (s) | Net/day | Net by day, min to max | Days > 0 | Fills/day (min) | Spread capture | Adverse 1 s | Inventory | Maker fees | Net per notional (bp) |
|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| 0 | 0.01 | 1 tick | 5 | -5,868.8 | -9,948 to -4,385 | 0/4 | 48,165 (32,654) | 249.8 | -1,660.2 | -2,110.7 | 4,006.6 | -2.93 |
| 0.5 | 0.01 | 1 tick | 5 | -1,747.8 | -3,302 to -1,051 | 0/4 | 13,112 (8,501) | 209.4 | -611.8 | -703.0 | 1,253.7 | -2.79 |
| 1 | 0.01 | 1 tick | 5 | -374.7 | -799 to -210 | 0/4 | 2,609 (1,724) | 77.1 | -182.9 | -157.1 | 293.4 | -2.55 |
| 2 | 0.01 | 1 tick | 5 | -35.6 | -194 to 63 | 2/4 | 391 (219) | 26.5 | -48.1 | -7.9 | 52.6 | -1.34 |
| 3 | 0.01 | 1 tick | 5 | -13.3 | -152 to 64 | 2/4 | 182 (79) | 17.9 | -25.8 | -6.6 | 23.6 | -1.11 |
| 5 | 0.01 | 1 tick | 5 | 11.0 | -24 to 37 | 3/4 | 66 (31) | 11.8 | -11.0 | 9.3 | 9.1 | +2.32 |
| 8 | 0.01 | 1 tick | 5 | 28.3 | 21 to 38 | 4/4 | 19 (9) | 4.6 | -1.6 | 27.1 | 2.5 | +19.87 |
| 0 | 0.1 | 1 tick | 5 | -5,072.1 | -7,878 to -3,994 | 0/4 | 39,600 (28,651) | 219.9 | -1,395.2 | -1,783.0 | 3,507.8 | -2.89 |
| 0.5 | 0.1 | 1 tick | 5 | -1,574.2 | -2,617 to -1,082 | 0/4 | 11,548 (8,067) | 183.7 | -545.9 | -639.5 | 1,118.0 | -2.82 |
| 1 | 0.1 | 1 tick | 5 | -403.2 | -678 to -287 | 0/4 | 2,608 (1,893) | 76.5 | -182.9 | -186.5 | 292.8 | -2.75 |
| 2 | 0.1 | 1 tick | 5 | -56.0 | -132 to 4 | 1/4 | 450 (270) | 28.3 | -52.7 | -26.0 | 57.9 | -1.93 |
| 3 | 0.1 | 1 tick | 5 | -2.7 | -93 to 62 | 2/4 | 181 (86) | 17.2 | -29.0 | 4.6 | 23.7 | -0.23 |
| 5 | 0.1 | 1 tick | 5 | 2.0 | -61 to 54 | 2/4 | 68 (39) | 10.5 | -11.9 | 0.7 | 8.7 | +0.44 |
| 8 | 0.1 | 1 tick | 5 | 16.0 | 7 to 21 | 4/4 | 13 (7) | 3.7 | -2.6 | 14.8 | 1.9 | +14.71 |
| 0 | 1 | 1 tick | 5 | -1,760.3 | -1,860 to -1,610 | 0/4 | 12,854 (11,793) | 90.0 | -485.9 | -614.1 | 1,236.0 | -2.85 |
| 0.5 | 1 | 1 tick | 5 | -576.7 | -637 to -511 | 0/4 | 4,027 (3,334) | 63.7 | -195.4 | -230.7 | 409.5 | -2.82 |
| 1 | 1 | 1 tick | 5 | -202.2 | -257 to -172 | 0/4 | 1,234 (1,080) | 35.1 | -84.2 | -94.6 | 142.6 | -2.83 |
| 2 | 1 | 1 tick | 5 | -49.0 | -75 to -25 | 0/4 | 270 (178) | 15.3 | -28.7 | -29.6 | 34.6 | -2.83 |
| 3 | 1 | 1 tick | 5 | -15.9 | -42 to -2 | 0/4 | 124 (56) | 9.5 | -14.4 | -10.1 | 15.2 | -2.09 |
| 5 | 1 | 1 tick | 5 | 1.2 | -11 to 11 | 2/4 | 43 (35) | 5.6 | -8.0 | 1.8 | 5.8 | +0.41 |
| 8 | 1 | 1 tick | 5 | 0.2 | -5 to 4 | 2/4 | 11 (3) | 1.8 | -1.7 | -0.2 | 1.3 | +0.23 |
| 1 | 0.1 | 0.25 | 5 | -433.1 | -737 to -303 | 0/4 | 2,883 (2,083) | 80.4 | -192.1 | -194.7 | 318.4 | -2.72 |
| 2 | 0.1 | 0.25 | 5 | -57.2 | -127 to 1 | 1/4 | 450 (270) | 28.6 | -51.1 | -27.4 | 57.9 | -1.97 |
| 3 | 0.1 | 0.25 | 5 | -2.4 | -102 to 70 | 2/4 | 181 (84) | 17.4 | -28.7 | 4.4 | 23.5 | -0.20 |
| 5 | 0.1 | 0.25 | 5 | 4.0 | -61 to 54 | 2/4 | 70 (35) | 10.5 | -11.7 | 2.8 | 8.7 | +0.90 |
| 1 | 0.1 | 1 | 5 | -1,017.3 | -1,693 to -719 | 0/4 | 7,818 (5,563) | 114.9 | -352.1 | -415.1 | 716.6 | -2.84 |
| 2 | 0.1 | 1 | 5 | -89.4 | -202 to -28 | 0/4 | 629 (435) | 32.3 | -62.5 | -43.6 | 77.6 | -2.30 |
| 3 | 0.1 | 1 | 5 | -8.3 | -104 to 65 | 2/4 | 183 (93) | 17.9 | -28.1 | -0.3 | 25.0 | -0.65 |
| 5 | 0.1 | 1 | 5 | 13.3 | -55 to 58 | 3/4 | 64 (28) | 10.8 | -12.1 | 12.0 | 8.8 | +2.93 |
| 2 | 0.1 | 0.25 | 60 | -56.8 | -125 to 3 | 1/4 | 448 (282) | 28.4 | -50.9 | -27.3 | 57.4 | -1.97 |
| 5 | 0.1 | 0.25 | 60 | 4.1 | -61 to 54 | 2/4 | 69 (35) | 10.5 | -11.6 | 2.9 | 8.7 | +0.91 |
| 2 | 0.1 | 1 | 60 | -105.0 | -209 to -59 | 0/4 | 692 (491) | 34.1 | -67.0 | -54.3 | 84.4 | -2.48 |
| 5 | 0.1 | 1 | 60 | 2.0 | -72 to 43 | 2/4 | 64 (25) | 10.7 | -12.0 | 0.7 | 8.8 | +0.45 |

### ETHUSDT

| Extra (bp) | gamma (1/bp) | Requote (bp) | Age (s) | Net/day | Net by day, min to max | Days > 0 | Fills/day (min) | Spread capture | Adverse 1 s | Inventory | Maker fees | Net per notional (bp) |
|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| 0 | 0.01 | 1 tick | 5 | -12,735.6 | -19,808 to -8,210 | 0/4 | 202,044 (155,249) | 949.7 | -4,351.4 | -4,674.2 | 9,010.1 | -2.83 |
| 0.5 | 0.01 | 1 tick | 5 | -4,285.2 | -6,997 to -2,599 | 0/4 | 50,097 (36,828) | 653.9 | -1,690.0 | -1,766.7 | 3,171.3 | -2.70 |
| 1 | 0.01 | 1 tick | 5 | -1,084.5 | -2,019 to -361 | 0/4 | 10,026 (4,766) | 235.8 | -528.7 | -511.9 | 807.1 | -2.69 |
| 2 | 0.01 | 1 tick | 5 | -163.2 | -421 to 65 | 1/4 | 1,326 (477) | 76.0 | -135.6 | -95.0 | 142.6 | -2.28 |
| 3 | 0.01 | 1 tick | 5 | -82.0 | -301 to 98 | 1/4 | 427 (146) | 39.2 | -54.4 | -71.0 | 49.4 | -3.30 |
| 5 | 0.01 | 1 tick | 5 | 3.5 | -119 to 103 | 2/4 | 126 (46) | 18.9 | -21.5 | -0.5 | 13.7 | +0.49 |
| 8 | 0.01 | 1 tick | 5 | 20.8 | -138 to 139 | 2/4 | 37 (9) | 10.0 | -8.5 | 16.3 | 4.3 | +8.75 |
| 0 | 0.1 | 1 tick | 5 | -8,330.9 | -10,908 to -6,922 | 0/4 | 122,830 (109,428) | 608.7 | -2,796.5 | -3,044.0 | 5,895.6 | -2.83 |
| 0.5 | 0.1 | 1 tick | 5 | -2,864.8 | -3,830 to -2,233 | 0/4 | 33,692 (28,936) | 426.8 | -1,112.5 | -1,183.1 | 2,108.0 | -2.72 |
| 1 | 0.1 | 1 tick | 5 | -818.3 | -1,241 to -412 | 0/4 | 7,314 (4,429) | 177.6 | -382.0 | -390.9 | 604.4 | -2.71 |
| 2 | 0.1 | 1 tick | 5 | -163.8 | -276 to -35 | 0/4 | 1,252 (509) | 65.6 | -113.8 | -99.4 | 129.2 | -2.53 |
| 3 | 0.1 | 1 tick | 5 | -56.4 | -156 to 37 | 1/4 | 469 (212) | 39.7 | -58.5 | -43.3 | 52.4 | -2.15 |
| 5 | 0.1 | 1 tick | 5 | -5.8 | -77 to 36 | 2/4 | 138 (34) | 20.4 | -22.0 | -10.4 | 15.0 | -0.76 |
| 8 | 0.1 | 1 tick | 5 | 7.6 | -37 to 82 | 1/4 | 41 (6) | 9.6 | -8.6 | 3.0 | 4.6 | +3.21 |
| 0 | 1 | 1 tick | 5 | -1,190.4 | -1,749 to -502 | 0/4 | 16,255 (5,681) | 97.6 | -382.0 | -428.8 | 859.1 | -2.77 |
| 0.5 | 1 | 1 tick | 5 | -438.1 | -612 to -268 | 0/4 | 4,838 (2,438) | 64.5 | -171.3 | -186.6 | 315.9 | -2.77 |
| 1 | 1 | 1 tick | 5 | -172.4 | -244 to -123 | 0/4 | 1,493 (845) | 37.5 | -80.7 | -86.4 | 123.4 | -2.79 |
| 2 | 1 | 1 tick | 5 | -62.9 | -76 to -37 | 0/4 | 454 (261) | 23.3 | -40.7 | -41.8 | 44.4 | -2.83 |
| 3 | 1 | 1 tick | 5 | -19.8 | -33 to -5 | 0/4 | 193 (97) | 14.9 | -20.9 | -14.2 | 20.3 | -1.94 |
| 5 | 1 | 1 tick | 5 | -0.4 | -10 to 8 | 2/4 | 49 (28) | 7.8 | -8.4 | -1.6 | 6.4 | -0.12 |
| 8 | 1 | 1 tick | 5 | 1.0 | -9 to 16 | 1/4 | 17 (10) | 3.7 | -3.7 | -0.3 | 2.2 | +0.92 |
| 1 | 0.1 | 0.25 | 5 | -849.6 | -1,231 to -438 | 0/4 | 7,799 (4,743) | 182.5 | -394.8 | -403.1 | 628.5 | -2.70 |
| 2 | 0.1 | 0.25 | 5 | -158.9 | -273 to -25 | 0/4 | 1,293 (596) | 68.3 | -114.5 | -93.8 | 132.7 | -2.39 |
| 3 | 0.1 | 0.25 | 5 | -53.5 | -154 to 37 | 1/4 | 489 (212) | 40.0 | -58.2 | -39.8 | 53.2 | -2.00 |
| 5 | 0.1 | 0.25 | 5 | -5.3 | -71 to 31 | 2/4 | 129 (28) | 20.2 | -22.2 | -9.9 | 14.8 | -0.70 |
| 1 | 0.1 | 1 | 5 | -1,801.7 | -2,482 to -1,305 | 0/4 | 23,876 (19,571) | 269.0 | -709.8 | -757.5 | 1,312.9 | -2.74 |
| 2 | 0.1 | 1 | 5 | -231.8 | -375 to -64 | 0/4 | 1,888 (1,029) | 77.0 | -140.6 | -134.9 | 173.5 | -2.67 |
| 3 | 0.1 | 1 | 5 | -63.5 | -163 to 29 | 1/4 | 542 (211) | 40.8 | -63.8 | -47.0 | 57.0 | -2.22 |
| 5 | 0.1 | 1 | 5 | 2.5 | -84 to 48 | 3/4 | 136 (32) | 20.6 | -22.1 | -1.8 | 15.6 | +0.32 |
| 2 | 0.1 | 0.25 | 60 | -161.2 | -274 to -26 | 0/4 | 1,281 (600) | 68.7 | -115.6 | -96.4 | 133.0 | -2.42 |
| 5 | 0.1 | 0.25 | 60 | -5.3 | -71 to 31 | 2/4 | 128 (28) | 20.2 | -22.2 | -9.9 | 14.8 | -0.70 |
| 2 | 0.1 | 1 | 60 | -232.2 | -377 to -74 | 0/4 | 1,950 (1,111) | 78.9 | -140.2 | -132.3 | 178.4 | -2.60 |
| 5 | 0.1 | 1 | 60 | -11.5 | -114 to 44 | 2/4 | 131 (26) | 20.2 | -22.1 | -15.4 | 15.5 | -1.45 |
