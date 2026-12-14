# M6 notes (features + featdump): proposed text for SPEC §6.1 and PROJECT.md

The coordinator merges this file into SPEC.md and docs/PROJECT.md. After that, delete it.

## Proposed SPEC §6.1 (replaces the bullet list)

### 6.1 Features (`features.hpp/.cpp`, `featdump`; grid default 100 ms of local time)

`featdump <in.evt> <out_prefix> [--grid-ms 100] [--rv-half-life-s 30]` writes `<prefix>.npy` (NumPy v1.0, `<f8`, C order, shape (n, 25)) and `<prefix>.json`. The JSON has these fields: symbol, date, tick_size, lot_size, grid_ms, n_samples, columns, warmup_end_ts_us, featdump_version, notes, gaps_us, gap_total_s, reset_refill_end_ts_us, snapshot_block_ts_us, dup_snapshot_blocks, n_valid, and run stats. `grid_ms` must divide 1000.

- **Sampling.** The row at T = k·grid (aligned to UTC) is the state after every event with local_ts ≤ T and after none with local_ts > T, whatever the event type or batch flag.
- **Columns.** The first three are `ts_us`, `mid` (= (b+a)/2·tick; NaN if a side is empty) and `valid` (both sides present, b < a, and not inside a gap).
- **OBI.** `obi_{1,3,5,10}` = (Σbid_n − Σask_n)/(Σbid_n + Σask_n), in lots.
- **Microprice.** `microprice_minus_mid_ticks` = (a−b)(qb−qa)/(2(qa+qb)).
- **Spread.** `spread_ticks` = a − b.
- **OFI.** `ofi_{100ms,1s,5s}` is the Cont–Kukanov–Stoikov L1 OFI, evaluated at every **book batch end**:
  - e = [b′≥b]qb′ − [b′≤b]qb − [a′≤a]qa′ + [a′≥a]qa;
  - it is summed over the batch ends in (T−W, T] and divided by the mean L1 depth (qb′+qa′)/2 over the same batch ends, which makes it scale-free across symbols;
  - it is 0 if the window holds no batch end.
- **Trade flow.** `tfi_{1s,5s,30s}` = (buy − sell aggressor lots)/(sum) over (T−W, T], or 0 if there are no trades. `trade_count_W` and `trade_vol_W` are totals over the window.
- **Realised vol.** `rv_ewma` = √(debiased EWMA of squared grid-step mid log-returns × 1000/grid_ms), with a half-life of 30 s.
- **Returns.** `ret_W` = ln(mid_T / mid_{T−W}), or NaN unless both samples are valid and in the same snapshot epoch.
- **Time of day.** `tod_sin` and `tod_cos` use seconds since UTC midnight.
- **Windows are exact.** Integer buckets of gcd(grid, 100) ms with integer running sums.
- **Before the book.** Trades before the first snapshot are skipped.
- **Resets (A1-S4).**
  - At the start of every snapshot block, all windowed state is cleared: the OFI and trade buckets, the OFI baseline, the mid history and the rv EWMA. No feature mixes the pre-gap book with the new snapshot.
  - A gap runs from the last non-snapshot book row before a mid-day block to the last row of that block.
  - Rows with gap_start < T < gap_end get `valid = 0`. This mask is an **offline post-pass**, because it needs the later snapshot, so it is a data-hygiene flag and not a real-time input. The streaming engine (used by mmsim) is strictly causal.
  - Downstream drops labels whose (T, T+h] intersects a gap.
- **Warm-up.** `warmup_end_ts_us` = the first snapshot + 30 s, rounded up to the grid (the feature warm-up). This is not the 30-minute strategy warm-up of §7.

## PROJECT.md: decision-log rows

| Decision | Alternatives | Reasoning |
|---|---|---|
| OFI evaluated at book batch ends | per row; per sample | Rows within a batch are transient states of one exchange message, so per-row OFI depends on row order. Per sample would lose the intra-interval flow. |
| OFI normalised by the mean L1 depth over the same batch ends | current L1 depth; time-weighted depth; raw lots | Scale-free across BTC and ETH. Integer sums keep it exact and reproducible in Python. |
| Windows from integer time buckets (gcd(grid, 100) ms) plus running sums | ring buffer of events with eviction | Fixed memory (300 buckets) and no growth. It is exact for (T−W, T] because W and T are bucket multiples. Integer sums do not drift. |
| Clear all windows at every snapshot block | keep windows and drop only the OFI baseline | Mid-day resets follow 0.9–2.1 s feed gaps (measured on ETH 2025-02/05/10). Pre-gap state may be stale (audit A1-S4). |
| Gap mask as an offline post-pass | causal (silence timeout) | A1 defines a gap retrospectively. Keeping the engine causal keeps the no-lookahead test meaningful. The mask only removes rows. |
| `grid_ms` must divide 1000 | arbitrary grid | Return windows are whole seconds of grid samples. |
| Window totals (not per-second rates) for trade count and volume | rates | The names say "over W". Trees are scale-invariant. |

## PROJECT.md: test findings (M6)

- **doctest** (`cpp/tests/test_features.cpp`, 12 cases) covers:
  - each feature on hand-built sequences;
  - exclusive left window edges;
  - an event at exactly T being included, and one at T+1 µs being excluded;
  - pre-book trades;
  - a reset that clears windows, records the gap, masks gap rows and has no OFI across the reset;
  - merged-snapshot duplicate detection;
  - gaps longer than 30 s;
  - grid-independence (50 and 500 ms grids against 100 ms);
  - the npy header.
- **No-lookahead acceptance test.**
  - Setup: 12 random T values (on and off the grid), each with 4 perturbation modes:
    - delete the future;
    - scramble the future;
    - inject a mid-day snapshot;
    - drop half the future.
  - In every mode, a book row and a trade are injected at T+1 µs.
  - Check: rows ≤ T are bit-identical (`memcmp`).
- **Python reference** (`python/mmml/features_ref.py`, an independent algorithm):
  - On the synthetic pytest .evt (2 resets), every column is bit-exact except the log, sqrt, sin and cos columns, which are within 1e-9 relative.
  - For the real-day 1-hour result, see the report.
- The full suite passes: `.\build.bat all` and pytest.
- **Real-data reference match.** ETHUSDT 2025-02-01, 00:00–01:00, 35,992 rows. The slice includes the 00:14:59.97–00:15:00.94 reconnect gap and reset.
  - Result: all 25 columns are **bit-identical** to the Python reference (max_abs 0, no NaN-pattern mismatch).
  - Reference run time: 82 s.
  - Command: `python -m mmml.features_ref data/bin/ETHUSDT_20250201.evt data/features/ETHUSDT_20250201 --hours 1`.
- **featdump on all 24 days.**
  - Totals: 20,735,873 rows in 92.0 s wall, 2.2–6.7 s per day. The OS cache was warm for some files, so this is not a benchmark.
  - Rows: 863,989–863,999 per day.
  - Gaps: 423 rows were gap-masked, and the largest daily gap total is 10.0 s.
  - Duplicate-row snapshot blocks: 0.
