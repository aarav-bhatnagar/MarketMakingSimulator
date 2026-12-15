# ML-Enhanced Market Making Simulator — Design & Evaluation Report

> This document tells the story of the project: what was built, why it was built that way, how it was tested, and what the results show. **SPEC.md** is the precise build contract (formats, models, milestones). **This file** explains the reasoning and the evidence behind it. Sections fill in as milestones complete. A section marked *Pending (Mn)* has not been reached yet.

**Status:** M0, M1 (data), M2 (L2 book + bench) and M4 (execution sim) complete; M3 (matching engine) and F1 (site) in progress. Last updated 2026-12-14.

## Contents
1. [Motivation & goals](#1-motivation--goals)
2. [Background primer & research summary](#2-background-primer--research-summary)
3. [Tools & environment](#3-tools--environment)
4. [Architecture](#4-architecture)
5. [Data](#5-data)
6. [Simulator design](#6-simulator-design)
7. [Strategy & ML](#7-strategy--ml)
8. [Evaluation methodology](#8-evaluation-methodology)
9. [Testing strategy](#9-testing-strategy)
10. [Performance engineering](#10-performance-engineering)
11. [Results](#11-results)
12. [Limitations & threats to validity](#12-limitations--threats-to-validity)
13. [Decision log](#13-decision-log)
14. [Timeline](#14-timeline)
15. [Future work](#15-future-work)

---

## 1. Motivation & goals

A market maker earns the bid-ask spread by quoting on both sides of the book. It pays for this in two ways:

- **inventory risk**: holding a position while the price moves;
- **adverse selection**: getting filled just before the price moves against it.

The classic Avellaneda-Stoikov (AS) model handles inventory risk by skewing quotes. It assumes the mid-price is a martingale, which means it has no view on where the price goes next. Short-horizon order-book signals, such as the imbalance between resting bid and ask volume, are known to carry information about the next few seconds of price movement.

The question this project answers is: **does feeding a machine-learned short-horizon signal into an AS quoter improve risk-adjusted returns after realistic costs, out of sample?**

Answering that honestly needs two things:

1. **A simulator realistic enough that the answer means something.** It replays the real L2 order book at full resolution. It models latency, so orders and cancels arrive late. It models queue position, so a resting order fills only after the volume ahead of it trades. It also charges exchange fees and enforces inventory limits. Many published backtests flatter market making by assuming instant, front-of-queue fills. This one is designed not to.
2. **An evaluation protocol that can't be fooled.** It uses walk-forward validation, touches each test day exactly once, gives the baseline the same tuning budget, and reports confidence intervals rather than point estimates.

**Success criteria**
- The C++ engine rebuilds the L2 book for BTC and ETH from 10M+ real updates, verified against a reference implementation, with throughput measured in events/s.
- The out-of-sample net Sharpe of AS + LightGBM vs AS-only is reported with block-bootstrap 95% CIs, including a paired CI on the difference. The result is reported whatever the sign turns out to be.
- A public website lets anyone inspect the results and watch the strategy trade.

## 2. Background primer & research summary

> **The full research note is in [RESEARCH.md](RESEARCH.md).** It covers the weaknesses of current market-making strategies and backtests, the hypothesis, exactly where ML is applied, and how LightGBM works and is used. In summary:
> - **The problem.** AS assumes the mid-price is unpredictable, so it quotes into predictable short-term moves and gets adversely selected. Typical backtests hide this with instant fills, zero latency and no fees.
> - **The fix we test.** A LightGBM forecast ŝ of the next 1 s mid move, computed from order-book imbalance, OFI and trade flow, shifts the AS reservation price: `r' = r + α·ŝ·s`. Inventory control, spread width and execution stay model-based. ML is used in exactly one place.
> - **How we judge it.** Out-of-sample IC and R² for the forecast; out-of-sample net Sharpe with a paired bootstrap CI for the economic value; ablations, including a linear-model baseline, to show why.


**L2 order book.** The exchange publishes the total resting size at each price level, without individual orders. An *incremental* feed sends "level p on side s now has size x" (x = 0 removes the level), after an initial snapshot. Rebuilding the book means applying these updates in order.

**Avellaneda–Stoikov (2008).** A market maker with risk aversion γ, holding inventory q, quotes around a *reservation price* `r = s − qγσ²τ` rather than the mid s. That shifts both quotes away from the side that would grow the position. The optimal total spread is `γσ²τ + (2/γ)ln(1 + γ/k)`, where k describes how fast fill probability decays with distance from mid. Guéant, Lehalle & Fernandez-Tapia (2013) derive closed-form solutions for the case with inventory limits.

**Order-book imbalance (OBI)** is `(bid volume − ask volume) / (bid volume + ask volume)` over the top n levels. It is a well-documented short-horizon predictor of the next mid move. Related signals:
- **microprice** (Stoikov 2018), an imbalance-weighted fair price;
- **order-flow imbalance, OFI** (Cont, Kukanov & Stoikov 2014), the net flow of liquidity added and removed at the best quotes.

**Stationary block bootstrap** (Politis & Romano 1994). PnL returns are autocorrelated, so a plain bootstrap understates uncertainty. Resampling blocks of random geometric length keeps the dependence structure. The mean block length is chosen with the Politis–White (2004) method.

References
- Avellaneda, M. & Stoikov, S. (2008). High-frequency trading in a limit order book. *Quantitative Finance* 8(3).
- Guéant, O., Lehalle, C.-A. & Fernandez-Tapia, J. (2013). Dealing with the inventory risk. *Mathematics and Financial Economics* 7.
- Cont, R., Kukanov, A. & Stoikov, S. (2014). The price impact of order book events. *Journal of Financial Econometrics* 12(1).
- Stoikov, S. (2018). The micro-price. *Quantitative Finance* 18(12).
- Politis, D. & Romano, J. (1994). The stationary bootstrap. *JASA* 89(428).
- Politis, D. & White, H. (2004). Automatic block-length selection for the dependent bootstrap. *Econometric Reviews* 23(1). (Corrected in Patton, Politis & White 2009.)

## 3. Tools & environment

| Area | Choice | Why |
|---|---|---|
| Engine language | C++20 | Replaying 10M+ events per run needs a tight, allocation-free loop. Fixed-point integer prices make book logic exact. |
| Compiler / build | MSVC 14.52 (VS 18 Build Tools) via `vcvars64.bat` + `cl`, driven by `build.bat`; no CMake | Same native-Windows technique as the author's earlier C++ project. Zero extra tooling, and `/W4 /WX /permissive-` keeps the code strict. |
| C++ libraries | doctest (tests) and nlohmann/json (configs), vendored single headers in `external/` | No package manager needed, and builds are reproducible. |
| Research language | Python 3.14 in `.venv`, pinned `requirements.txt` | polars for fast CSV conversion, numpy/scipy for statistics, pytest. |
| ML model | LightGBM 4.7.0 (CPU) | Strong on tabular features, fast, deterministic when seeded. |
| Data | Tardis.dev free samples (Binance USDT-M perps, 1st of each month) | Real tick-level incremental L2 + trades, with no cost or API key. |
| Front end | React + TypeScript + Vite on GitHub Pages | A static, free, permanent public link. Canvas rendering for the replay. |
| Dev process | Claude Code with five project sub-agents (`.claude/agents/`) | Separates concerns (data, engine, research, front end) and adds an independent read-only **backtest auditor** to catch leakage. |

**Machine:** AMD Ryzen AI 9 HX 370, 31 GB RAM, NVIDIA RTX 5080 Laptop GPU, Windows 11.

**GPU finding.** We tested whether the RTX 5080 could speed up LightGBM training. The PyPI LightGBM 4.7.0 wheel for Windows is built **without** GPU support (`GPU Tree Learner was not enabled in this build`). CPU training on 2M rows × 30 features × 200 rounds took **8.8 s**. That is fast enough that a source build with GPU support isn't justified for now. We will revisit this only if hyperparameter searches become a bottleneck.

## 4. Architecture

```
Tardis .csv.gz ─(Python: download, convert)─> data/bin/<SYM>_<DATE>.evt   (32-byte fixed records)
        ├─> bench.exe     events/s throughput
        ├─> featdump.exe  feature matrix (.npy) ─> Python: labels, LightGBM, walk-forward ─> .sig signal stream
        └─> mmsim.exe     backtest (AS or AS+ML, reads .sig) ─> PnL series, results, replay clips
                                                           └─> Python: bootstrap, report, site export ─> GitHub Pages
```

Key architectural decisions (details in §13):

- **Features are computed only in C++.** Training (via `featdump`) and backtesting (inside `mmsim`) call the same code. This removes a whole class of train/serve skew bugs.
- **LightGBM is not linked into C++.** Python writes predictions as a timestamped signal stream. The simulator releases each prediction only after a modelled inference latency. This keeps the C++ build dependency-free and makes the "no peeking" guarantee explicit and testable.
- **A compact binary event format.** Parsing CSV at tens of millions of rows per day would dominate runtime. Converting once to fixed 32-byte records makes replay I/O-trivial, and keeps the throughput measurement about the engine itself.
- **A portable engine core.** No OS-specific code goes into `cpp/src`, so the same engine can later compile to WebAssembly and run in the browser (milestone M11).

## 5. Data

**Source.** Tardis.dev free samples for `binance-futures`:
- `incremental_book_L2`: level updates with snapshot rows;
- `trades`: each trade with its aggressor side.

Both have exchange and local timestamps in microseconds. The symbols are BTCUSDT and ETHUSDT. The planned range is 2024-12-01 → 2025-11-01, which is 24 symbol-days.

**Schema (verified 2025-11-01):**
```
incremental_book_L2: exchange,symbol,timestamp,local_timestamp,is_snapshot,side,price,amount
trades:              exchange,symbol,timestamp,local_timestamp,id,side,price,amount
```

**Data facts and caveats**
- The free samples cover only the **1st of each month**, so the test days are non-contiguous. That is acceptable for evaluating a strategy that goes flat at the end of each day. It does mean that regime changes between months show up as unmodelled jumps between folds.
- A `HEAD` request returns 404 while `GET` works. The downloader uses `GET` only.
- **Time ordering.** Events are ordered by **local** timestamp, which is what a trading client actually sees. Exchange-to-local feed latency is therefore taken from real data, not assumed.

**Pipeline (M1).**
- `mmml.data.download` resumes from partial files with HTTP `Range` and retries with backoff. It never silently overwrites a file of the wrong size. 48 files (15.9 GB) downloaded in 635 s.
- `mmml.data.convert` reads with pyarrow, checks every row (on-grid price and amount, no nulls, known sides, correct symbol), merges book and trades with one stable sort on local time, and writes `.evt` (SPEC §3.1).
  - The first version held a whole day in RAM and peaked at 13.7 GiB on the largest day. It was rewritten to spill to disk, which peaks at 5.4 GiB and is ~25% slower.
  - Both versions produced byte-identical files for all 24 days.

**Dataset statistics.** Full per-day table: [`results/summary/data_summary.md`](../results/summary/data_summary.md).

| scope | days | events | book rows | trades | `.evt` size |
|---|---:|---:|---:|---:|---:|
| BTCUSDT | 12 | 1,251,160,162 | 1,219,427,169 | 31,732,993 | 40.0 GB |
| ETHUSDT | 12 | 1,413,097,066 | 1,357,431,827 | 55,665,239 | 45.2 GB |
| **All** | **24** | **2,664,257,228** | **2,576,858,996** | **87,398,232** | **85.3 GB** |

![Events per symbol-day](images/data_summary.png)
*Events per symbol-day, with the trade share above each bar. Generated by `python -m mmml.data.plot_summary` from the `.evt` files.*

**What the data showed:**
- **Tick and lot sizes:** BTCUSDT tick 0.1 / lot 0.001, ETHUSDT tick 0.01 / lot 0.001. Every row of all 24 days is exactly on the grid, and the grid is not coarser than that.
- **Ordering:** no timestamp inversions in any source file. Feed latency p50 is 2.6–3.7 ms and p99 is 5.5–13.9 ms.
- **Snapshot resets:** 1–7 snapshot blocks per day. The book must handle mid-day resets, not only the opening snapshot.
- **Trades before the book:** on many days trades start within 0.1 s of midnight but the first snapshot arrives 0.7–2.0 s later. The engine ignores trades until a book exists.
- **Deletes:** level deletes are 15–21% of BTC book rows and 4–9% of ETH book rows.
- **Busiest day:** ETH 2025-08-01 has 219M events, 3× the quietest day.

## 6. Simulator design
### 6.1 L2 order book (M2)

**Structure**
- Each side is a dense array of quantities indexed by `price − base`, so update, delete and lookup are O(1).
- Each side has a **two-level bitmap**: one bit per tick, plus one summary bit per 64-bit word. When the best level empties, the next one is found with `countl_zero`/`countr_zero`.
- Levels outside the window go in a sorted flat vector.
- There is no heap allocation, no exception and no virtual call per event.

**The window size came from the data, not from theory**
- Binance diff streams update the *whole* depth. At the end of BTC 2024-12-01 the book held 30,612 bid and 18,872 ask levels.
- With a 2^15-tick window, 6% of updates spilled into the far store and throughput fell to 20–28M events/s.
- With 2^21 ticks (BTC ±$104k, about 32 MiB), the same day has just 506 far updates.

**Checked against reality**
- `validate` replays every day through both the fast book and a `std::map` reference book, comparing the best prices and top 10 levels at every one of **112.4M batch ends**.
- Result: **0 mismatches on all 24 days**, 0 crossed or locked books, and 1–7 snapshot resets per day handled.
- About 3% of rows delete levels that were never in the 1000-level snapshot. These are expected, and they are counted, not treated as errors.

*Still pending (M3, M5; M4 is in §6.2):*
- the **L3 matching engine**:
  - price-time priority;
  - the add, cancel, modify, partial-fill and full-fill semantics;
  - why a dense price ladder with intrusive FIFO lists, an order-ID → pool-index map for O(1) cancel, and a pre-allocated order pool were chosen over `std::map`/`std::list`, with their complexities;
  - the edge-case and differential tests;
- the event loop;

### 6.2 Execution simulator (M4)
Modules: `latency.hpp`, `fees.hpp`, `portfolio.hpp`, `exec_sim.hpp/.cpp`, plus two hooks added to `l3_synth` (`apply_trade` with a partial replay, `rotate_front_phantom`). The exact rules are in SPEC §5; this is the reasoning.

- **Our orders are real engine orders** (`owner = self`) in the same FIFO as the phantom exchange liquidity, so fills are queue-aware by construction. A fixed table of 64 own-order slots plus reserved report/scratch vectors keeps the event path allocation-free.
- **Two clocks (A1-B1).** The strategy decides on local time. An order joins its level just before the first market event with `exch_ts ≥ arrive_exch_ts`, and an event fills it only if `arrive ≤ exch_ts < cancel_arrive`. Because the trade and depth streams have different feed lags, an order can already be in the engine when a print with an earlier exchange time arrives. Such orders are pulled out for that print and re-inserted ahead of their successor, so the print neither fills them nor moves them. Cancelled orders remain fillable by lagging prints for 50 ms of local time.
- **Reconciliation (A1-B2).** A print whose exchange time is at or before the last depth update at its level is already in the depth. It consumes no phantom volume. Its effect on our position is re-attributed to front-of-queue consumption: exactly when the covering decrease was recorded while we rested there, otherwise by a virtual FIFO walk. Unit test: the trade-first and depth-first orderings give the same fill and the same phantom volume under all three cancel models.
- **Split, post-only, crossing, gaps, EOD.** These are the A1-B3 time-weighted split (E_prev = the previous depth batch), A1-S3 post-only rejects at arrival, A1-S2 cross fills (the phantom add trades against our order as maker), A1-S4 gaps (`find_reconnect_gaps`, an offline scan of the day; orders are cancelled and submits rejected inside a gap) and the A1-S9 book walk at the end of the day.
- **Accounting.** Position in lots and cash in ticks·lots are exact integers; fees are doubles. `ExecSim::consistent()` checks the engine's own volume against our order table, order by order.

**Smoke run (dev day d1, BTCUSDT 2024-12-01; `bin/release/execsmoke.exe data/bin/BTCUSDT_20241201.evt`).** A trivial join-the-touch quoter, 1 lot per side, `q_max` 10, 5 ms latency, requote every 100 ms. It quotes for 60 min after a 30 min warm-up, over 6.15M events. Not a strategy result.
| cancel model | fills (lots) | trade / cross / reflected / split-dependent | fees (USDT) | PnL after EOD exit (USDT) | checks |
|---|---|---|---|---|---|
| uniform | 2,441 | 82.9% / 16.1% / 0.9% / 30.8% | 47.11 | −64.17 | ledger OK, engine OK, final q = 0 |
| back (pessimistic) | 2,153 | 78.4% / 20.9% / 0.8% / 31.9% | not recorded | −57.07 | ledger OK, engine OK, final q = 0 |

107 post-only rejects, 2,658 already-reflected prints (220 used a recorded decrease), 0 gaps in this slice, 0 engine errors, 0 ineligible fills.

## 7. Strategy & ML
**AS baseline (M5, `cpp/include/mmsim/strategy_as.hpp`, `cpp/apps/mmsim.cpp`).** Rolling-horizon AS in tick units: `r = s − q·γ·σ²·τ + α·signal_ticks`, `δ = γσ²τ + (2/γ)ln(1+γ/k)`, bid = ⌊r − δ/2⌋, ask = ⌈r + δ/2⌉, clamped so neither crosses the exchange touch. σ² is a debiased EWMA variance rate (ticks²/s) on the 100 ms grid; k is fitted per day on the 30-min warm-up prints (see the decision log); order size is a fixed notional capped at 5% of the warm-up median touch (A1-N4); q is in order-size units and |q| ≤ q_max is a hard worst-case guard. `mmsim <config> <evt>` writes `results/runs/<UTC>_<name>_<SYM>_<date>/` with config.json, meta.json (git hash, engine version, SHA-256 of the `.evt` and its sidecar), pnl_1min.csv, fills.csv and summary.json (fills, fees, PnL decomposition: spread capture, inventory, maker fees, EOD exit cost, 1 s adverse selection). Arms: `as`, `flat`, `fill_matched`.

Smoke run (dev day, defaults in `configs/as_default.json`, untuned, first 90 min of BTCUSDT 2024-12-01, run `20261215T012150Z_as_default_BTCUSDT_20241201`): 2,245 fills, max |q| 50 = q_max, net −319.5 USDT, of which maker fees −221.8, spread capture +11.1, inventory −108.1, EOD exit −0.7; ledger, engine and q_max checks OK. Sanity sweep on the same hour: γ = 0 → 2,500 fills, γ = 0.01 → 762 fills and max |q| 24 (larger γ reduces |q|); entry latency 0 / 5 / 50 ms → 2,254 / 2,245 / 2,013 fills (with zero *cancel* latency too, 2,227, i.e. fewer than at 5 ms, so the "zero latency fills more" check holds for entry latency only; the probable cause, fewer stale-quote fills, is untested). At 2 bps maker fee the untuned baseline loses money on this hour; tuning happens on dev/validation days only.

Provenance and open checks (2026-12-15): these runs used the then-uncommitted M5 code on top of `c620c65`; their meta.json wrongly says `git_dirty: false` because the check ignored untracked files (fixed afterwards; no simulation code changed). They must be repeated from a committed build before being cited. Windows Device Guard then blocked newly built executables, so three things are not verified: the rerun from a commit, the ASan test run with `strategy_as`, and the `fill_matched` arm, which compiles but has never been run. *Update, same day:* the last two are now verified (§9, Audit M5); the rerun from a commit is still open.

**Dev-day tuning, AS only (2026-12-15, run `20261215T133048Z_tune-as1`).** 33 settings on four days per symbol. Widening cuts the loss from thousands of USDT a day to tens, but no setting with at least 100 fills on every day is profitable at base fees. Between 0 and 3 bp of extra half-spread, the 1 s adverse move grows as fast as the spread captured. Tables and the proposed grid: `results/summary/dev_tuning_as.md`.

![Net PnL per day against quote width](images/dev_tuning_as.png)

*Development days, not a test result. AS only, base fees, γ = 0.1 per bp, 1-tick requote. Run `20261215T133048Z_tune-as1`.*

Still pending (M6–M8):
- the feature set and why each feature is there;
- labels and horizon choice;
- LightGBM setup;
- how the signal enters the quotes (reservation-price shift, spread skew).

## 8. Evaluation methodology
*Pending (M7–M8).* This section will cover:
- the walk-forward design;
- the anti-leakage rules and how each is enforced;
- the Sharpe definition;
- the bootstrap implementation and its validation on synthetic data.

## 9. Testing strategy
**M1 tests:**
- 44 pytest tests with synthetic CSV.gz files and a fake HTTP server (resume, retry, wrong-size refusal, every converter failure case, round-trip of `.evt` and `.sig`).
- **Independent spot check:** I rebuilt ETH 2025-11-01 directly from the raw CSVs with a separate script (not using `convert.py`). All 71,600,245 rows match the `.evt` exactly in every field, including the snapshot flag.

**M6 tests (features):**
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

**M2 tests:**
- 19 doctest cases with 4,160 assertions, covering snapshots, deletes, best-price scans across bitmap words, recentering, the far fallback and depth queries.
- Randomized equivalence against the reference book: 1M ops at a narrow window, and 500k ops at the default window.
- `validate` on all 24 real days: 0 mismatches. I independently re-ran it on ETH 2025-06-01 (97M events): 0 mismatches.

**M4 tests (execution sim):** `test_exec_sim.cpp` (12 cases), `test_latency.cpp`, `test_fees.cpp`, `test_portfolio.cpp`. They cover:
- queue depletion by trades, with partial fills;
- each cancel model on the SPEC case (10 ahead, us, 10 behind, a decrease of 5 leaves 5 ahead under `front` and 10 under `back`; `uniform` lands in between and is deterministic per seed);
- depletion by cancels and then a fill;
- A1-B2 trade-first vs depth-first equivalence under all three models, plus a reflected print with no recorded decrease;
- trade-through;
- arrival latency (a pending order; an engine order with a later-local print whose `exch_ts < arrive`), and cancel latency (a print before the cancel arrives fills, one after does not; removal after the hold);
- post-only rejects, a cross fill without a print, and the time-weighted vs pessimistic split;
- gap detection, cancellation and rejoining at the back;
- inventory limits, an exact EOD book walk (cash, cost vs mid, fees), fee arithmetic with a rebate, and jitter bounds and FIFO order.

Full suite: 92 cases, 0 failures. ASan was not run because it is not installed on this machine.
- **Finding:** cross fills are 16–21% of fill volume in the smoke run, so A1-S2 matters. When we absorb a crossing phantom add it is removed from the replayed book until the next update at that level (see §12).

**Audit M4 (backtest-auditor, 2026-12-15, review of `a36bc0c`).** All findings fixed the same day; result effect on the 1 h BTC d1 smoke run (`results/m4perf/after_uniform.txt` → `after_audit_fixes_uniform.txt`): fills 2,441 → 2,438, PnL before EOD −64.12 → −64.02 USDT, reflected rotation 32,260 → 14,716 lots.

| Finding | Severity | Resolution |
|---|---|---|
| A1-B2 record matched only `r.exch == last depth`: a second depth update at the level hid the covering decrease, and the walk rotated the full print on top of the cancel share (optimistic) | Major | Match the earliest record with `exch ≥ T`, then the next; one record per decrease (32 slots, stale > 1 s reusable, live evictions counted: 0 in the smoke run); no rotation when a covering decrease exists but no record does (114 prints in the smoke run). Test: E1 decrease, E2 update, print → 6 ahead in all cancel models |
| Jitter and own ids depended on earlier days (`msg_seq_`, `next_own_id_` not reset) | Major | Reset per day; day added to the jitter key. Test: day A then B equals a fresh B |
| Prints dropped by `expire_zombies` / pre-arrival cancels were silent | Minor | Counted (`dropped_prints`, ring of the last 16 removed orders), printed by execsmoke (0 in the smoke run) |
| A1-B3 split went to only one of our orders per level | Minor | One placement per order (cumulative max of the desired ahead amounts) |
| EOD liquidation ignored the cancel latency; shortfall priced at the last level | Minor | `begin_liquidation` sends cancels through the latency and stops submits; shortfall priced 50 bps beyond the last level walked; SPEC §5: M5 books the exit cost into the last 1-min return |
| Undisclosed approximations: common random numbers across arms; gap cancels use the A1-S4 snapshot | Note | Disclosed in SPEC §5 and §12 |
| Test gaps: lagging print after the hold, trade-through via the reflected path | Note | Tests added (106 cases in the suite, ASan clean) |

**Design audit A1 (backtest-auditor, 2026-12-14, before any execution or ML code).** A read-only reviewer was asked to find anything that would make the final Sharpe claim optimistic, leaky or statistically invalid. It found 6 blockers, 11 should-fix items and 7 notes. All were accepted and written into SPEC as binding rules, each tagged `A1-…`.

| ID | Finding | Resolution (SPEC) |
|---|---|---|
| B1 | Our orders were matched against market events on local time, which hides the 3–14 ms feed delay and undercounts stale-quote pick-offs | Two clocks: decisions on local time, matching on exchange time (`arrive_exch_ts`) (§5) |
| B2 | Book-before-trade tie order replays a trade against a book that already reflects it, double-counting volume and inflating fills | Reconcile trades and depth on exchange time; trades before book rows within a group (§5) |
| B3 | Depth diffs are batched, so volume that arrived before us was always put behind us | Time-weighted split of increases, plus a pessimistic option (§5) |
| B4 | Developing on full-day results contaminates test days; "add days if needed" is optional stopping | Dev days d1–d4, frozen pre-registration, test ledger (§7.1) |
| B5 | 50+ ablation cells invite picking the best one | One pre-specified primary comparison; Holm-adjusted ablations (§7.1) |
| B6 | With negative edge, trading less raises Sharpe without any signal value | Tune on mean PnL with a fill floor; flat and fill-matched control arms; PnL decomposition (§8) |
| S1 | Cancel-position sensitivity labels were inverted | Swapped (`front` optimistic, `back` pessimistic) |
| S2–S3 | Missed adverse fills when the book crosses our price without a print; marketable-on-arrival orders | Fill on crossing; post-only rejects (§5) |
| S4–S5 | Reconnect gaps and the exact sampling instant were under-specified | Gap rules; `local_ts ≤ T` sampling with stronger perturbation tests (§5, §7) |
| S6–S7 | No model-latency default; one validation day both picks hyperparameters and α | 1 ms default, swept; global hyperparameters on dev days, no refit (§7) |
| S8 | √525600 assumes i.i.d. minutes; only 16 test symbol-days; BTC/ETH same-day dependence | Lo-adjusted Sharpe, studentized paired CI, day-level Wilcoxon, joint calendar-day resampling (§8) |
| S9–S11 | EOD exit cost too light; arms used different random draws; input hashes too weak | Book-walk exit cost inside the Sharpe series; per-event keyed RNG; full-file hashes (§5, §9) |

*Still pending:*
- the unit-test inventory;
- the equivalence test against a reference order book;
- the no-lookahead perturbation test;
- statistics checked against known cases;
- a log of `backtest-auditor` findings and how each was resolved.

**Audit M5 (backtest-auditor, 2026-12-15, day loop and `mmsim`).** All findings fixed the same day. On the full day BTC 2024-12-01 with `configs/as_default.json`, `fills.csv` and `pnl_1min.csv` are byte-identical before and after (runs `20261215T130010Z_before_BTCUSDT_20241201` and `20261215T131610Z_after_BTCUSDT_20241201`, both from uncommitted trees): 28,944 fills, net −4,287.60 USDT. The defaults use equal latencies without jitter, and that day has a valid book at the warm-up end and a full last minute, so none of the fixed cases occur in it.

| Finding | Fix | Test |
|---|---|---|
| Major: nothing stopped a test day from being simulated | `mmsim` refuses any symbol and date (from the `.evt` header) that is not a dev day, unless given a frozen pre-registration listing it; one ledger line before every `run_day` (SPEC §7.1). The generated demo market is exempt | `test_day_guard.cpp`; by hand on synthetic `.evt` files: refusals exit with 5, a 14-simulation search wrote 14 lines. No test day was run |
| Major: a slow submit delayed the other side's cancel | Cancels of both sides are sent before any submit; latency sweeps move both latencies together (SPEC §6) | Entry 50 ms, cancel 1 ms: no fill outside the order's live window. Fails with the old order |
| Major: `fill_matched` could miss its target silently | `matched`, status and achieved count are reported; any failure exits with 4 | Every status. First 90 min of BTC d1: target 1,500 gives 1,495 (`20261215T131748Z_fm1500_BTCUSDT_20241201`); target 3,000 is flagged because AS has 2,245 (`20261215T131820Z_fm3000_BTCUSDT_20241201`) |
| Minor: series off whole minutes after a late start; exit cost in a sliver return | Next sample on the whole minute; a tail shorter than 59 s is merged | Gap at the warm-up end; a day cut 0.3 s past a minute |
| Minor: inventory PnL was a residual, so the decomposition could not fail | Accumulated as Σ position × Δmid and checked against equity | Error on the full day −3.6e-12 USDT |
| Check of the `--sig` hook | No change needed: date and symbol are checked on load, a stale value counts as 0, and the model latency is applied once | Exact count of decisions with a signal; a stale signal equals a zero signal |

New `run_day` tests also cover changed future events and abs(q) ≤ q_max with cancels in flight. Suite: 128 cases pass in debug and under ASan.

**Audit of the test-day protection (backtest-auditor, 2026-12-15, review of `0da2c8c`).** No test day had been simulated and no pre-registration exists yet. The files used in the tests are made up.

| Finding | Fix | Test |
|---|---|---|
| `mmsim` and `splits.py` wrote different ledger lines; one `mmsim` line made `walkforward` raise KeyError | One line schema, repeat rule and lock file for both (SPEC §7.1); the ledger is found from the repository, not the working directory | Both suites read one fixture; eight threads logging the same experiment give one line |
| `mmsim` could repeat a test day without a trace | A repeat of the same day and settings needs `--rerun-reason`; renaming the run, writing 1 as 1.0 or changing the fill target does not avoid it; a `fill_matched` search is one experiment | `mmsim` program run end to end on a synthetic day in a temporary git repository |
| The pre-registration was checked for existence, not content | Every field must equal it (or a listed ablation), and the tuned fields, horizon and model must equal the fold's frozen selection file; whole day, clean git tree, one prereg hash for the whole ledger | 14 changed config fields, 5 selection fields and 4 signal fields are each refused with the field's name, with no ledger line and no run directory |
| `execsmoke` and the browser build had no guard; a relabelled header passed as a dev day | `execsmoke` refuses test days; the browser build loads only `SYNTHETIC`; events must lie on the header date (5 s margin) | A day relabelled as BTC 2024-12-01 or as the demo market is refused. On the 8 dev files the first event comes 0.05 to 1.04 s after midnight and the last 8 to 48 ms before the next, so none needs the margin |
| `fill_matched` accepted a signal | α = β = 0 is required on every day | Exit code 2 |
| A model-latency sweep below 100 ms looked informative | Documented in SPEC §6: 1 µs to 100 ms give the same run | 1 µs, 1 ms and 100 ms give identical fills; 0 and 100.001 ms do not |
| The decomposition test would have passed with a residual inventory PnL | The test rebuilds inventory PnL from the fill and grid rows, and injects a 0.01 USDT equity fault that the check must report | With the residual formula put back, the test fails |

On the first 40 minutes of BTC 2024-12-01, `fills.csv` and `pnl_1min.csv` are byte-identical to those of the previous build.

**M9 tests (streaming and the faster replay path):**
- `test_event_source.cpp`: a small day whose chunk boundaries fall at every position, so that they split an equal-`local_ts` group, a snapshot block and a gap: same event order, gaps and first and last time. A synthetic day with reconnects gives the same backtest in chunks of 1, 7 and 4,096 events as in memory, for every cancel model. The file source is checked for the time limit, rewind, a wrong date and a file cut short.
- The level index equals `std::map` over the whole price range. Phantom orders by reference give the same fills and queues as the v0 engine with our own orders in the book.
**Audit before freezing the settings (2026-12-15).** No pre-registration exists yet and no test day was run. The pre-registrations in the tests are made up.

| Finding | Fix | Test |
|---|---|---|
| Critical: signal runs were not checked against the pre-registration; any model or `--exp-id` could print a test-day IC before the selections, and another `--ledger` needed no pre-registration | The prereg holds the model configuration, and a run must equal it or a listed ablation; `exp_id` is its hash; real symbols need the official ledger; the feature days must be the registered ones | 13 deviations refused, with no ledger line and no run directory |
| Test-day IC was visible before the strategy ran | Metrics are withheld, also where the day is a later validation day, until both primary arms have finished; `walkforward --score` adds them | Withheld with no result, one arm, or a failed check; shown after both |
| Dev days were the first four files, so `--min-test-index 6` or a missing d1 file would have tuned on d5 | Fixed dates; indices above 5 are refused | Python and C++ lists compared; missing, extra and shifted days refused |
| An ablation's first selection file was accepted after tuning on the day had begun | Refused, whatever the reason | Guard test and end-to-end `mmsim` test |
| `featio` read `gaps`, but `featdump` writes `gaps_us`, so labels across reconnect gaps were kept (on the dev days only 2025-02-01 has a gap, of about 1 s per symbol) | Reads `gaps_us`; a file without it is refused | Sidecar with the keys of a real one |
| Input hashes covered the first and last 1 MB only | Full-file BLAKE2b from the cache of `mmml.data.hashes`; older dev runs can still be verified | One changed byte in the middle of a file changes the hash |
| Is the IC of 0.45 an artefact? | `scripts/check_signal_validity.py` recomputes `obi_1` and the 1 s label from raw events with its own book, cutting the stream at each sampled time | See below |

**Re-audit of these fixes (2026-12-15).** The findings above are fixed; the review found these further points.

| Finding | Fix | Test |
|---|---|---|
| Major: a selection for d5 could name fold 6's model. Its validation-day `.sig` has a d5 header, but the model was stopped early on d5, so the run would look ahead. An ablation's model with the same horizon could run as the primary | AS+ML runs need a `signal` ledger line for this fold's test day, model, prereg and model configuration, in `mmsim` and in Python | Both scenarios end to end through `mmsim`, in the test and the validation stage; one fixture for both languages |
| The list of development trials missed eight BTC 2024-12-01 runs in an agent worktree, one of them reported as lost, and checks in temporary directories | All are listed with their results. `--extra-root` adds run directories, and `required` runs must be found | Missing root refused; one run in two roots listed once |
| An ablation's IC was shown once the primary arms had run | It also waits for the ablation's own AS+ML run | Four `result` lines added one at a time |
| The tracked test ledger made the tree dirty, so a second signal run was refused | That one file is excluded, as in `mmsim` | Real git repository, also with a similarly named file |
| Bootstrap seed and resample count were not registered | Part of `claim` (10,000 resamples) | Wrong or missing values refused |

**Signal check** (dev day BTC 2025-03-01, run `20261215T181025Z_signal-validity_BTCUSDT_20250301`). At 20,000 random grid times, `obi_1` agrees exactly and the label to within 2·10⁻¹⁵. On these times the IC of `obi_1` is 0.445 and that of the LightGBM forecast 0.461 (HAC standard errors 0.009), the same with pipeline and recomputed values; over the whole day they are 0.440 and 0.452. If the label starts 6 ms after the forecast, they are 0.442 and 0.457. Lookahead in `obi_1` or in the label is therefore ruled out on these times. **Limits:** only `obi_1` and the two labels were recomputed independently. The other 21 features of the LightGBM forecast were not, so its IC is checked only on the label side. The `.evt` reader and the IC function are shared with the pipeline, so an error in either would show in both. The check does not show that the signal can be traded after fees, and this day was used for development.

**M11 tests (browser simulator):**
- **doctest** (`cpp/tests/test_backtest.cpp`, 3 cases): determinism, the trace not affecting the run, signal use (α = 0, stale, no lookahead), refusal of corrupt slices.
- **Node** (`npm --prefix site run test:sim`), on the synthetic market: the decoded events have the SHA-256 of the generated ones; every signal value equals the imbalance formula recomputed from the events up to that time; repeated runs and a fresh instance give identical bytes; position, cash, fees and PnL rebuilt from the fill rows match the engine; invalid input is refused. With `--native DIR` it compares native `mmsim` run directories: 22 summary values bit-equal and every `fills.csv` row equal in four configurations, one with the signal (α = 1). The same held earlier on a recorded 16-minute development slice, which is not published.
- **pytest** (`python/tests/test_synth_market.py`): the market is seeded and never crossed, the signal has no lookahead, and the shipped files are the output of the generator.
- **Build guard**: the site build was made to fail by a manifest with another source, a stray data file, a `sim/` folder and a slice that does not match the manifest.
- **Headless Chrome**: runs through the Web Worker at 1440 and 390 px in both themes, with the same numbers as native.

## 10. Performance engineering
**M2 L2 replay: preliminary numbers.** Measured on a machine that was *not* idle, so these are not headline-grade.
- Over all 24 days (2.66B events), `apply` with I/O excluded runs at a median **94.1M events/s**, and per-file rates vary from 65 to 167M/s.
- With a best-price and depth-5 query at every batch end it runs at 71.7M/s. Streaming from disk (warm cache) gives 55.1M/s.
- Against the `std::map` reference book on the same two days: **128.0M vs 8.0M events/s, about 16× faster**.
- The headline figure will be re-measured on an idle machine at M9.
- Optimisation ideas logged for M9: LTCG or an inline fast path for `apply`, and prefetching ladder slots.

**M3 matching engine: preliminary numbers.** Machine busy with other agents; AMD Ryzen AI 9 HX 370, MSVC 14.52 `/O2 /Oi /MD`. `mebench`: warm-up 1 + median of 5; per-op `__rdtsc` (TSC 2.0 GHz, 20 ns timer overhead subtracted). Flows: synthetic `make_flow` seed 1 (2M ops), and real L3 flow from l3_synth on the first 30M events of BTCUSDT and ETHUSDT 2025-11-01 (29.0M / 32.8M ops). Logs: `results/m3/mebench_v1.txt`, `results/m3/mebench_opt1.txt`.
- Correctness: the differential test (optimised vs v0) passed 100M random ops with 0 divergences (`mebench --diff`). The real flows also gave identical results, fills and final state.

| Flow | v0 std::map+list | optimised v1 | + opt 1 (IdMap locality hash) |
|---|---|---|---|
| synthetic, M ops/s | 7.42 | 8.85 | 50.1 |
| BTC real, M ops/s | 3.28 | 9.22 | 23.4 |
| ETH real, M ops/s | 5.59 | 17.95 | 24.1 |
| BTC add p50/p99 ns | 291/1032 | 140/401 | 50/200 |
| BTC cancel p50/p99 ns | 200/1282 | 40/431 | 70/401 |

- **Opt 1:** the v1 IdMap used Fibonacci hashing, which scatters sequential IDs, so every lookup missed into a 128 MB table. Opt 1 replaced it with a fold, `h = k ^ (k>>32); h ^= h>>20`, so consecutive IDs share cache lines. Kept, with the differential test green.
- Further optimisations (hot/cold split, prefetch, smaller ladder slots) move to M9.
- **M4 note (measured during the smoke run, not a benchmark):** the full L3 path (l3_synth + engine + exec sim) runs at about 0.15M events/s on BTC. The same slice with no quoting runs at the same speed (40.4 s and 43.9 s vs 42.0 s), so the cost is in l3_synth's phantom maintenance, not the exec sim. That speed is about 9 min per BTC day, and it is an M9 target: the uniform-cancel FIFO walk and the snapshot-end level scan are the suspects.
- **M4 perf fix (2026-12-15): L3 replay path 0.16M → 4.46M events/s (27×), results bit-identical.** Profiled with a temporary synth-only harness that timed each event class: even no-op book rows (L2 size = phantom volume) cost ~1 µs, and the per-event cost grew with the number of tracked levels. Cause: `l3_synth` keyed its `(side, px) → level` IdMap as `side << 32 | px`. IdMap's locality fold (M3 opt 1) reduces that to `px ^ side`, so bid and ask levels over the same price range claimed the same home slots, and linear probing merged ~29k levels into one long cluster. The suspects in the note above (the uniform-cancel FIFO walk, the snapshot-end scan) were not the cause.

  | Change | Before | After |
  |---|---|---|
  | Level key `(px << 1) \| side` (each level gets its own home slot) + uniform-cancel walk from the nearer end of the FIFO (same pick: lot r from the front is lot v−1−r from the back) | 37.77 s, **0.16M ev/s**, 6.1 µs/event | 1.38 s, **4.46M ev/s**, 0.22 µs/event |

  Method: `execsmoke data/bin/BTCUSDT_20241201.evt` (defaults: 30 min warm-up + 60 min quoting, 6,152,129 events, uniform cancels), wall time of the replay loop, median of 5 runs, before binary built from `a36bc0c`. AMD Ryzen AI 9 HX 370, MSVC 14.52 `/O2 /Oi /DNDEBUG /MD`, machine not idle. The split between the two changes is not resolved: single runs are noisy (the front model, which the walk change does not touch, measured 3.05M and 5.28M ev/s in two runs), and the key fix alone measured 2.3M ev/s in one uniform run. Bit-identity: the execsmoke summaries for uniform, front and back match line for line apart from the wall-time line (`results/m4perf/before_*.txt` vs `after_*.txt`). The 106-case doctest suite (engine differential tests included) and the ASan build pass.

**M9, part 1: full-day `mmsim` runs (2026-12-15, preliminary).** AMD Ryzen AI 9 HX 370, MSVC 14.52 `/O2 /Oi /DNDEBUG /MD`. The machine was busy with two studies, so before and after ran alternately. "Before" is commit `704e070`. `wall` is the day loop; after the change it includes reading the file.

| Run (`configs/as_default.json`) | Events | Before | After | Speedup | Peak working set |
|---|---|---|---|---|---|
| BTC 2024-12-01, full day, 1 run each | 83,432,860 | 69.6 s, 1.20M ev/s | 17.7 s, 4.72M ev/s | 3.9x | 2,713 → 141 MiB |
| BTC 2025-03-01, first 180 min, median of 3 | 17,468,752 | 14.4 s, 1.21M ev/s | 4.0 s, 4.37M ev/s | 3.6x | 689 → 128 MiB |
| ETH 2025-03-01, first 180 min, median of 3 | 19,070,850 | 11.2 s, 1.70M ev/s | 4.6 s, 4.15M ev/s | 2.4x | 727 → 116 MiB |

Full process time for the BTC day, with start-up, the scan and the output files: 71.9 s → 19.2 s. Runs: `20261215T182121Z_as_default_BTCUSDT_20241201` (before), `20261215T182233Z_as_default_BTCUSDT_20241201` (after); logs in `results/m9/` (local only).

A sampling profile of 90 minutes of BTC put 37% of the time in the level lookup of `l3_synth` and 20% in the phantom cancel. The steps, on the same 90 minutes (6,686,407 events; typical wall time of 2 to 3 runs):

| Change | Before → after |
|---|---|
| Stream the file in 512 KiB chunks after one scan pass | 3.7-4.8 s → 4.6-5.3 s (the file read moves into the timed part); memory 355 → 149 MiB |
| Level index: hash table → paged array; level state 96 → 64 bytes (one cache line); hot engine functions inline | 5.1-5.4 s → 2.7-2.9 s |
| Phantom orders by pool reference, not in the id map; prefetch 16 and 8 events ahead; no zeroing of two 1 KiB scratch arrays per book row | 2.5-2.7 s → 1.6-1.8 s |

- **Why the hash table was slow:** it had room for 65,536 prices per side before its slots wrapped. Over a day the tracked levels spread across far more ticks, so probe runs kept growing. This fits the slowdown over a day: 3.2M ev/s in the first 90 minutes of BTC 2024-12-01, 1.2M over the whole day.
- **What is left:** the uniform cancel walks the linked orders of a level to find the drawn lot (37% of the time now), and the file read takes 12%.
- **Bit-identity:** `fills.csv`, `pnl_1min.csv`, `config.json` and `summary.json` (without wall time and run id) are equal in 17 slice runs and on the full day. The slices cover the three cancel models, runs with and without a signal, tick and bp settings, both gap days (2025-02-01, with quoting on before and after the gap), jitter, the pessimistic split, `flat` and `fill_matched`. The WebAssembly build of the new core gives the same bytes as the committed module in 12 runs on the demo market.

*Still to come:*
- the benchmark method: warm-up, median of 5 runs, and per-op `__rdtsc` latency with the timer overhead subtracted;
- L2 replay throughput in events/s;
- matching-engine throughput in orders/s and p50/p99/p99.9 latency per operation, from Google Benchmark and the latency harness;
- an optimisation log in the form *change → before → after (throughput, p99)*, starting from the v0 `std::map` + `std::list` engine.

## 11. Results
*Pending (M8–M9).* This section will hold:
- the headline Sharpe table with 95% CIs and the paired ΔSharpe CI;
- per-day PnL;
- ablations (horizon, feature subsets, spread skew, fee and latency sensitivity).

Every number will cite its run ID.

## 12. Limitations & threats to validity
Known from the design, and to be expanded with evidence:
- **No self-impact.** Our orders are not inserted into the replayed book. This is reasonable only for small size.
- **Queue position is reconstructed, not observed.** L2 data doesn't show individual orders. Exchange liquidity is rebuilt as synthetic L3 "phantom" orders, and where cancels come from in the queue is a modelling choice (uniform by default, with front and back as sensitivity runs).
- **Cross fills consume the crossing phantom add.** When an opposite update reaches our price (A1-S2), the phantom add trades against our order and that volume is missing from the replayed book until the next update at that level. This is a small self-impact, and it shows up as "explained" drift in the l3_synth diagnostics.
- **A1-B2 re-attribution is approximate** when several of our orders share one level, or when a print is only partly covered by a recorded decrease (SPEC §5 M4 details).
- **Common random numbers are only approximate across strategy arms.** Cancel draws are keyed per market event (A1-S10), but each draw is scaled by the phantom volume at that level, which our own fills and placements change. Two arms that diverge in their orders can therefore see different picks after the first divergence at a level.
- **Gap cancels are optimistic.** Inside a reconnect gap (A1-S4) our orders are cancelled at the gap start with no latency and no fills, using the snapshot that ends the gap. A live system would not know about the disconnect immediately, and its orders could fill while it was blind.
- **Non-contiguous sample days.** There are a limited number of test days, which means wide confidence intervals.
- **One venue, two symbols, a single 12-month window.**

## 13. Decision log

| Date | Decision | Alternatives considered | Reasoning |
|---|---|---|---|
| 2026-12-14 | Build natively on Windows with MSVC (`vcvars64` + `cl` + `build.bat`), no CMake | WSL Ubuntu (g++ 15); MSVC + CMake/Ninja | Author's preference and existing workflow (FlappyBirdC++). It keeps the toolchain minimal. Profiling on WSL would have been easier, but that was outweighed. |
| 2026-12-14 | Data from Tardis.dev free first-of-month samples | Recording live via Binance WebSocket; paid Tardis API | Real full-resolution L2 data immediately and at no cost. The trade-off is non-contiguous days (§5). |
| 2026-12-14 | Compute features only in C++; Python consumes `featdump` output | Compute features in Python for training | A single implementation removes train/backtest feature skew. |
| 2026-12-14 | Precompute predictions as a `.sig` stream instead of linking LightGBM into C++ | LightGBM C API; treelite or lleaves codegen | No C++ dependency. Inference latency is modelled explicitly. Lookahead is easy to audit. |
| 2026-12-14 | Order events by local timestamp, with stable tie-break | Exchange timestamp | Matches what a real client observes, and uses real feed latency. |
| 2026-12-14 | Front end: static React site on GitHub Pages now (option A), in-browser WASM sim later (option C) | Local FastAPI live app; Streamlit | Public, free and robust first. WASM adds interactivity later without blocking the main deliverable. |
| 2026-12-14 | LightGBM on CPU | GPU (RTX 5080) | The PyPI wheel has no GPU support, and CPU training is already fast (8.8 s for 2M×30×200 rounds). |
| 2026-12-14 | Keep the engine core portable standard C++ | Use Windows-specific I/O (mmap) in the core | Needed for the WASM milestone. OS-specific fast paths go in `cpp/apps/` only. |
| 2026-12-14 | Apply ML only to the mid-price forecast; keep inventory and spread control as AS closed form | End-to-end learned quoting policy (e.g. RL) | The martingale assumption is AS's main blind spot. A narrow ML role keeps risk control auditable, and α = 0 recovers the baseline exactly. |
| 2026-12-14 | Add a linear-regression ablation on the same features | LightGBM only | Separates "imbalance is informative" from "nonlinear trees add value". |
| 2026-12-14 | Build both the static results site and the in-browser WASM sim as core deliverables. The site starts now from a mockup (track F1), and WASM starts once the AS strategy works (M5). | Static only; WASM as an optional extra | The static site shows rigorous results; WASM lets visitors test their own parameters. Starting the site early means the recruiter-facing part is never last-minute. |
| 2026-12-14 | Add an L3 price-time-priority matching engine, and run our quotes as real orders in it on top of L2→L3 reconstructed queues | Only track a statistical `queue_ahead` counter on the L2 book | Queue position becomes explicit FIFO instead of a formula. The engine is also a strong standalone component, with ops, edge cases, O(1) cancel and pools, benchmarked on realistic flow. |
| 2026-12-14 | Matching engine: dense price ladder + intrusive FIFO lists + ID→pool-index hash map + pre-allocated pool; keep a `std::map`/`std::list` v0 | Use `std::map` levels only; per-order heap allocation | O(1) add, cancel and modify with no steady-state allocation and cache-friendly layouts. v0 serves as both the correctness oracle and the "before" benchmark. |
| 2026-12-14 | Per-op latency harness (`__rdtsc`, overhead-subtracted) plus vendored Google Benchmark | Google Benchmark only | Google Benchmark reports mean time per iteration well, but the p99 latency per operation needs every operation timed individually. |
| 2026-12-14 | L2 window 2^21 ticks, far levels in a sorted flat vector | Narrow window + `std::map` fallback | Real diff streams update the full depth. A narrow window sent 6% of updates to the slow path; the wide window keeps it near 0, and a flat vector avoids node allocations. |
| 2026-12-14 | Converter in pyarrow with a disk spill and one stable argsort | polars; all-in-RAM sort | The in-RAM version peaked at 13.7 GiB. The spill version peaks at 5.4 GiB for ~25% more time, and its output is byte-identical. |
| 2026-12-14 | Crossed-book check in C++ `validate`, not the converter | Rebuild the book in Python | It needs a full book rebuild, which the C++ engine already does at ~100× the speed. |
| 2026-12-14 | Adopt all audit A1 findings before writing the execution sim and ML code | Fix issues as they come up during M4–M8 | Fixing the design is cheap now. Fixing after test-day results exist would be tuning on the test set. |
| 2026-12-14 | Validation tuning maximises mean net PnL with a fill floor, not Sharpe | Maximise Sharpe | With negative edge per fill, a strategy can raise its Sharpe just by trading less (audit A1-B6). |

| 2026-12-14 | M6: OFI evaluated at book batch ends | per row; per sample | Rows within a batch are transient states of one exchange message, so per-row OFI depends on row order. Per sample would lose the intra-interval flow. |
| 2026-12-14 | M6: OFI normalised by the mean L1 depth over the same batch ends | current L1 depth; time-weighted depth; raw lots | Scale-free across BTC and ETH. Integer sums keep it exact and reproducible in Python. |
| 2026-12-14 | M6: Windows from integer time buckets (gcd(grid, 100) ms) plus running sums | ring buffer of events with eviction | Fixed memory (300 buckets) and no growth. It is exact for (T−W, T] because W and T are bucket multiples. Integer sums do not drift. |
| 2026-12-14 | M6: Clear all windows at every snapshot block | keep windows and drop only the OFI baseline | Mid-day resets follow 0.9–2.1 s feed gaps (measured on ETH 2025-02/05/10). Pre-gap state may be stale (audit A1-S4). |
| 2026-12-14 | M6: Gap mask as an offline post-pass | causal (silence timeout) | A1 defines a gap retrospectively. Keeping the engine causal keeps the no-lookahead test meaningful. The mask only removes rows. |
| 2026-12-14 | M6: `grid_ms` must divide 1000 | arbitrary grid | Return windows are whole seconds of grid samples. |
| 2026-12-14 | M6: Window totals (not per-second rates) for trade count and volume | rates | The names say "over W". Trees are scale-invariant. |
| 2026-12-14 | Sharpe on 1-min mark-to-mid PnL, 365-day annualization; walk-forward with one-shot test days; paired stationary-bootstrap CIs | Daily Sharpe; k-fold CV | 1-min sampling gives enough observations from about 20 test days. k-fold would leak future information in time series. |
| 2026-12-15 | M4: our orders are real `owner=self` orders in the L3 engine FIFO | Statistical `queue_ahead` counter per quote | Partial fills, trade-through and cancel models come out of FIFO matching, and the M3 differential test already covers the matching. |
| 2026-12-15 | M4: an order joins the engine at the first event with `exch_ts ≥ arrive`; prints that are ineligible for it pull it out and re-insert it at the same position | Activate on the local clock; ignore stream-lag inversions | Trade and depth feed lags differ by milliseconds. Without the pull-out, a print that happened before our arrival could fill us (the A1-B1 test case). |
| 2026-12-15 | M4: cancelled orders stay fillable by lagging prints for 50 ms of local time after the cancel arrives | Remove at the first event past the cancel arrival; keep forever | Removing at once would let a lagging print skip a stale quote, which is optimistic. 50 ms covers the measured p99.9 feed latency (~21 ms on BTC d1). |
| 2026-12-15 | M4: already-reflected prints consume no phantom volume; their queue effect is re-attributed (record path or virtual FIFO walk) via `l3_synth::rotate_front_phantom` | Replay every print (M3 behaviour); undo and redo the depth cancel | Replaying double-counts volume (A1-B2). Undo/redo would need per-order history. Rotating keeps the phantom volume V exact and the decision independent of our orders, so both arms see the same phantom totals. |
| 2026-12-15 | M4: A1-B3 window `E_prev` = previous depth batch exchange time (stream-wide) | Previous update at the same level | Binance diff messages batch all levels over one interval, so arrival time within the batch is what matters. |
| 2026-12-15 | M4: gaps from an offline scan of the day (`find_reconnect_gaps`) | Detect online at snapshot start | A1-S4 defines a gap from the last book row before the snapshot, which is only known afterwards. This is a data artefact, not market information, so the sim may know it. Features still use the causal M6 rules. |
| 2026-12-15 | M4: exact integer cash (ticks·lots, int64) and double fees | Double cash | No drift. The smoke run checks a ledger rebuilt from the reports against the portfolio exactly. |
| 2026-12-15 | M4: jitter from a counter-based hash keyed on our message sequence number, not `std::mt19937_64` | Seeded mt19937_64 (old SPEC table) | A1-S10 asks for keyed streams and our own mapping. SPEC table updated. |
| 2026-12-15 | M4 perf: l3_synth level key `(px << 1) \| side` + uniform pick walked from the nearer end of the FIFO (0.16M → 4.46M ev/s, bit-identical) | Per-level Fenwick/order-statistic tree for the uniform pick; change IdMap's hash; profile-guided rewrite | Profiling showed the cost was probe chains in the level index, not the walk. The key change is one line and cannot change results (iteration over `levels_` is insertion-ordered). The nearer-end walk picks the same order by construction. A Fenwick tree would need hooks into every engine mutation, and the target was already met. |
| 2026-12-15 | Audit M4: A1-B2 records, one per decrease, matched earliest-first with `exch ≥ T`; no rotation when the covering decrease has no record | Keep the last-depth match; rotate anyway | The last-depth match missed records whenever a second update followed (optimistic). Not rotating when the record is lost is the conservative choice. |
| 2026-12-15 | Audit M4: jitter keyed on (seed, day, seq), sequence and own ids reset per day | Global sequence across days | A test day's draws must not depend on which days were replayed before it (frozen evaluation, A1-S10). |
| 2026-12-15 | Audit M4: one A1-B3 placement per own order at a level (cumulative max) | Forbid two own orders per level | The strategy may re-quote at a price while an old order's cancel is still in flight; forbidding it would change strategy behaviour. |
| 2026-12-15 | Audit M4: EOD exit via `begin_liquidation` (cancels through the latency) and a 50 bps shortfall penalty | Instant cancel; shortfall at the last level | Orders can still fill while cancels are in flight. Pricing the shortfall at the last walked level understates the exit cost. |
| 2026-12-15 | M5: AS units: prices in ticks, σ² as a variance rate in ticks²/s (EWMA of Δmid²/Δt on the 100 ms local-time grid, debiased), τ in s, q in units of the order size | σ of log returns; q in lots | Keeps γ, k and τ comparable across BTC and ETH and across order sizes; the grid sample is the state after all events with `local_ts ≤ T`, as in featdump. |
| 2026-12-15 | M5: k from OLS of ln N(dist ≥ d) on d over half-tick bins of warm-up print distance to the exchange mid, only bins with ≥ 20 prints and d ≤ `k_fit_max_ticks` (20) | MLE of an exponential; fit over all depths | An all-depth fit on BTC d1 gave k = 0.038/tick, with 235 bins out to ~117 ticks weighted equally. The cap was added after seeing that dev-day fit (k = 0.057 with it). A likely but untested cause of the long tail is that the batched depth mid lags the prints. The cap is a dev-day parameter (SPEC §7.1), flagged for the auditor. |
| 2026-12-15 | M5: decisions on a fixed 100 ms local-time grid (`decision_ms`), one order per side, cancel/replace on the requote rule | Decide on every book batch | Same grid as features and `.sig`, so a signal stamped T is usable at the first decision ≥ T + model latency; bounded order traffic (kMaxOwn = 64 in ExecSim). |
| 2026-12-15 | M5: the strategy enforces abs(q) ≤ q_max itself, worst case (position + every working order on that side, incl. cancels in flight + the new order) | Rely on ExecSim's q_max reject | q_max is in order-size units, and the size is only known at warm-up end (after ExecSim is built). The worst-case guard makes max abs(q) ≤ q_max a hard invariant (checked in every run). |
| 2026-12-15 | M5: warm-up end = first event + 30 min, rounded up to a whole UTC minute; the 1-min series starts there flat | Start at exactly t0 + 30 min | Minute-aligned series line up across days and arms (paired bootstrap). |
| 2026-12-15 | M5: input hash = full-file SHA-256, cached in `<file>.evt.sha256` (size + mtime key) | xxhash; hash on every run | hashlib-checkable (verified against Python on the stats sidecar); a 2.7 GB day is hashed once. |
| 2026-12-15 | M5: fill-matched arm = bisection on an extra half-spread over whole-day reruns, keeping the closest fill count | Scale δ multiplicatively | An additive widening stays meaningful when δ is near zero; each rerun is deterministic. |
| 2026-12-15 | Audit M5: the guard lives in `mmsim` (`cpp/apps/day_guard.hpp`) and works from a list of dev days; everything else is refused by default | A list of test days; a check in the core | A new or mislabelled day fails closed. The core must stay free of file I/O for the WebAssembly build. |
| 2026-12-15 | Audit M5: the ledger line is written before the run, one per simulation | One line per `mmsim` call, after it finishes | Aborted runs and search steps also expose the test day. |
| 2026-12-15 | Audit M5: one message FIFO, cancels first | Separate FIFOs for entries and cancels | One session that never reorders is the more conservative model. Sending cancels first is what a careful client does. |
| 2026-12-15 | Audit M5: `fill_matched` tolerance 1% (at least 1 fill), stopping at the first match; AS at or below the target is always flagged | Always use every iteration and keep the closest | Fill counts move in steps, so an exact match may not exist. Stopping early means fewer test-day simulations. |
| 2026-12-15 | Audit M5: a last interval shorter than 59 s is merged into the previous one | Drop the tail; keep a short last return | The exit cost stays in the series, inside a return of normal length. |
| 2026-12-15 | M11: the day loop moved from `mmsim.cpp` to the core (`backtest.hpp/.cpp`, `run_day`), used by `mmsim` and the WebAssembly build | A second loop for the browser | One implementation cannot drift. On a 16-minute slice of BTC 2025-03-01, fills, 1-min series and every summary value are identical before and after the move in three configurations. |
| 2026-12-15 | M11: `run_day` accepts a `.sig` stream (`mmsim --sig FILE`): α·ŝ·s with the §3.2 visibility and freshness rules; `mmsim` refuses α or β ≠ 0 without one | Leave the hook at 0 until M7/M8 | The browser control for α needs it. Tested for α = 0 nesting AS exactly, stale values falling back to AS, and no lookahead. Not yet reviewed by `backtest-auditor`. |
| 2026-12-15 | M11: commit the built `mmsim.wasm` and `mmsim.mjs` (about 143 kB), built by `scripts/build_wasm.sh` with Emscripten pinned to 7.0.5 | Install Emscripten in the Pages workflow | Simpler: the workflow needs no 700 MB toolchain. The cost is that the files must be rebuilt by hand when the core changes; `npm --prefix site run test:sim` compares them with native runs. |
| 2026-12-15 | M11: no recorded market data or model output is published. The browser demo runs on a synthetic market, and the planned replay theater must do the same | Ship a recorded dev-day slice; ask for written permission; describe the demo without running it | The [Tardis terms](https://docs.tardis.dev/legal/terms-of-service) cover sample data. Clause 9.2 forbids passing on Data or Manipulated Data, or offering functionality that uses them (a backtesting platform is named). Clause 9.5(b) forbids publishing a model trained on the data or access to one, so the `.sig` slice cannot ship either. The site build fails unless its market data is the synthetic one. |
| 2026-12-15 | Site plan: a live demo on the synthetic market (M11), and later an explorer of precomputed real results (M10). Explorer rules: charts and statistics from logged runs only; any time series aggregated to 10 minutes or longer, with points at least 10 minutes apart; no event-level data, fills, quotes or model files; every chart cites its run ID | Live runs on recorded data; results without an explorer | The demo shows how the engine behaves, and the explorer shows what the study found. The rules follow clauses 9.2, 9.3 and 9.5(b) of the Tardis terms. The explorer waits for the tuned strategy and real runs. |
| 2026-12-15 | M11: `synth_market.py`, a seeded generator with hand-set constants: a hidden order-flow pressure tilts displayed size, trade side and the direction of price jumps. Signal = 2 · (B − A)/(B + A) ticks on the best 5 levels | Resample or fit recorded events; reuse the random-walk test generator `synth.cpp` | Nothing is derived from recorded events; only the order of magnitude of published aggregates guided the constants. The correlation of the imbalance with the next 1 s mid move is 0.16 by construction, so α has a visible but mild effect. The formula is public and recomputed from the events in the test. |
| 2026-12-15 | M11: the recorded-slice exporter (`export_slice.py`) was removed | Keep it as a local developer option | The native comparison runs equally well on the synthetic market, and with no exporter there is no recorded file that could reach the build. |
| 2026-12-15 | Test days: the run must equal the frozen prereg field by field, and unknown fields are refused | Record the config and compare it in a later audit; check a list of important fields | A later audit comes after the test day is spent. A full comparison cannot miss a field that is added later. |
| 2026-12-15 | Tuned parameters come from a frozen selection file per symbol and fold, tied to the prereg hash and `d_{i−1}` | Put them in the prereg; trust the command line | They are known only after tuning on `d_{i−1}`, which for later folds is itself a test day. Values are in `mmsim` units (ticks). |
| 2026-12-15 | `mmsim` derives the experiment ID from a hash of the settings; a `fill_matched` search logs every step but counts once | A name given by the user; one line per search | A name can be changed to hide a repeat. Logging each step keeps aborted searches visible. |
| 2026-12-15 | Ledger lock: a lock file created exclusively, as Python already did | OS file locks (`LockFileEx`, `flock`) | The same few lines work in both languages. A crash can leave the file behind; the error message says to delete it. |
| 2026-12-15 | `execsmoke` refuses test days outright | Give it the prereg options | It is a smoke test with its own quoter, which can never equal the pre-registered one. |
| 2026-12-15 | Site redesign: a short landing page that opens with the order-book surface and the browser simulator, then one figure per topic; the detail moves to five sub-pages built as separate Vite entries | Keep one long page and trim it; a client-side router | The single page ran to about 5,200 visible words, too many for a first reading. Real HTML files give each topic a working URL on GitHub Pages without a fallback page, and WebAssembly loads only where it is used. Illustrative, synthetic and pending labels are kept |
| 2026-12-15 | M5 tuning: widening, γ and the requote threshold are set in bp and converted with the mid at the end of the day's warm-up | Grids in ticks | One grid means the same on BTC and ETH and at every price level. The warm-up mid is known before scoring, so there is no lookahead. |
| 2026-12-15 | M5 tuning: fill floor of 100 maker fills on every day used for the choice | No floor; 50 or 200 | SPEC §8 gives no number. It was set before the grid ran but after two trial runs. 50 and 200 also leave no profitable setting; 200 gives the same choices. |
| 2026-12-15 | M5 tuning: no AS setting that meets the floor is profitable at base fees on the dev days; fees and the fill model stay unchanged | Lower the maker fee; drop the floor | Best eligible: BTC −35.6 and ETH −53.5 USDT/day (run `20261215T133048Z_tune-as1`, `results/summary/dev_tuning_as.md`). The positive means at 5-8 bp rest on few fills and price direction. |
| 2026-12-15 | Proposed for the pre-registration (not frozen): 32 configurations per arm, both with the extra half-spread; AS gets a finer width grid, AS+ML spends on α | AS grid × α grid for AS+ML | With the product grid, AS+ML gets more tries than AS and gains from selection alone. `check_grid_parity` refuses unequal counts. SPEC §7 still has the old wording. |
| 2026-12-15 | `tune.py` copies `mmsim.exe` into the study directory, limits workers by free memory and refuses non-dev days itself | Run `bin/release` directly; a fixed worker count | A rebuild cannot change a running study. A day takes 2.5-4.5 GB in memory. The day check does not depend on the binary. |
| 2026-12-15 | `gamma`, the requote threshold and the extra half-spread can be given in bp; `run_day` converts them with the mid at the end of the warm-up, unrounded, with a requote minimum of 1 tick | Convert in the harness with a 31-minute reference run; round to whole ticks | The selection file is written before the test day's price is known. Rounding would make a setting mean different things at different prices, and quote prices are rounded anyway. First 8 hours of BTC 2025-01-01 at 2 bp: fills (44) and 1-min series are identical to the tick run (`20261215T174250Z_bp-check-bp_BTCUSDT_20250101`, `20261215T174232Z_bp-check-ticks_BTCUSDT_20250101`) and to the same window of the `tune-as1` run with its separately computed mid. The mids are equal; the requote threshold differs by 5e-7 ticks because `tune.py` rounded to 6 decimals. |
| 2026-12-15 | Both forms of one setting are an error, also when one comes from the config file and the other from `--set` | Let bp win | A silent winner could hide a wrong setting. `null` removes the file's value. |
| 2026-12-15 | Tuning on a past test day is a separate `--stage validation`, allowed only after finished test runs of AS and AS+ML on that day | Allow any grid run after the fold; tune on dev days only | Walk-forward needs `d_{i−1}`, which is the previous fold's test day. The ledger order makes sure that no day is tuned on before it is tested. |
| 2026-12-15 | `mmsim` adds a `result` line (fills, checks) when a test run has finished | Accept the line written before the run; read `summary.json` of the logged run | The line before the run also exists for crashed runs, and a later repeat would come after tuning. The run directory can be moved or edited. It also gives the fill target that `fill_matched` must use. |
| 2026-12-15 | The prereg lists every grid point for both arms; counts must be equal and selections must be listed points | One list of values per field | The two arms do not use product grids of the same shape. A list can be counted and checked directly. |
| 2026-12-15 | The dev ledger accepts only dev days and never carries a prereg hash | Point `--prereg` to a missing file; write the hash from the freeze on | Development is not bound by the pre-registration, and one ledger holds one hash. |
| 2026-12-15 | M9: `run_day` reads a portable `EventSource` in chunks; the native app supplies the file, tests and WASM a memory buffer | Memory-mapped file; load the day once and share it between processes | A plain buffered read needs no OS calls and bounds memory on every platform. The one virtual call is per chunk, not per event. |
| 2026-12-15 | M9: a scan pass before the replay finds the gaps, the last event time and any event off the header date | Cache the gaps in a sidecar file | The date check belongs to the test-day guard and must see every event of the file that is replayed. A sidecar can go stale. The replay must deliver the same number of events as the scan, or the run fails. |
| 2026-12-15 | M9: level index is a paged array over the whole price range | A larger hash table; Fibonacci hashing | Two reads and no probing, whatever the day's price range. Costs 2 MB plus 32 KB per 4,096-tick page in use. |
| 2026-12-15 | M9: phantom orders are not in the engine's id map; `l3_synth` reaches them by pool reference | Keep every order in the map | Only the synthesiser touches them, always after walking the level, so the map cost cache misses for nothing. The v0 engine still uses ids, so the differential test also checks this shortcut. |
| 2026-12-15 | M9: cache prefetch through one small header, with a no-op fallback | No prefetch; intrinsics in the engine | A hint cannot change results, and the core still builds with any C++20 compiler. |
| 2026-12-15 | The experiment ID of a signal run is a hash of its model configuration | A chosen name checked against the prereg | A name can be changed to hide a repeat. `mmsim` derives its ID in the same way. |
| 2026-12-15 | Test-day IC is computed later from the stored `.sig` files, once both primary arms have finished | Compute it and only suppress the printout; drop the test-day IC | A number that was never computed cannot leak through a log or a file. Scoring the stored predictions is no second use of the model. |
| 2026-12-15 | Only symbols starting with `SYN` may use another ledger on non-dev days, and their files must be marked as synthetic | A `--synthetic` flag | A flag would also open real days. Unknown symbols count as real. |
| 2026-12-15 | Selections that share a name must share the model; another model or horizon needs its own selection | Check this only when `mmsim` runs | The mistake is found at the freeze, not after the first test day. |
| 2026-12-15 | The headline claim needs both the block-bootstrap interval and the exact day-level Wilcoxon test | Either one; the bootstrap alone | With 8 dates the minute bootstrap leans on asymptotics, and the Wilcoxon test alone ignores the size of the difference. Requiring both can only lower the false-positive rate. |
| 2026-12-15 | Development trials are collected by a script; purposes are written by hand in `configs/dev_trial_notes.json` | A list kept by hand | A run without a purpose stops the script, so no trial is left out silently. |
| 2026-12-15 | BLAKE2b for Python input hashes | SHA-256 as in `mmsim` | `data/hashes.json` already holds BLAKE2b hashes of the data files, so nothing has to be hashed twice. |
| 2026-12-15 | M10: `export_site.py` writes every published result into one schema with a run ID and a `stage` (development or test). The site build checks each field and refuses unknown ones, a development day labelled as test, and any series finer than 10 minutes | One file format per chart; a check in Python only | One schema lets the final test result appear without new page code, and the page says pending until then. A check in the build also covers files edited by hand. |
| 2026-12-15 | Development studies are not shown on the site; they stay in this report and `results/summary/` | Results explorer of the AS tuning runs on the Evaluation page | The site is for results worth reporting. The tuning study (`20261215T133048Z_tune-as1`, no eligible setting profitable) is documented in `results/summary/dev_tuning_as.md`. |
| 2026-12-15 | The ledger's `signal` line ties a model to its fold; variants are compared by model configuration, not by name | Encode the fold in the model ID of the `.sig`; compare selection names | The line is written by the run that trained the model and cannot be edited into a selection file. Ablations that change only the execution share the primary's model. |
| 2026-12-15 | Evaluation driver (`mmml.run_walkforward`): a whole fold, ablations included, finishes before the next fold tunes on its test day | All primary folds first, then the ablations | No choice can be made on a day while some of its test runs are still open. The cost is that the headline numbers arrive at the end. |
| 2026-12-15 | Proposed rule when no setting meets the fill floor on the validation day: take the setting with the most fills (then the higher net PnL), for both arms; the fold is flagged and counted in the report | Drop the day; do not trade; ignore the floor | The floor is read from `min_fills_per_day` in the pre-registration (proposed key). The fallback is always a grid point, as the guard requires, keeps all test days, and does not reward an arm for not trading. SPEC has no rule; it must be confirmed before the pre-registration is frozen. |
| 2026-12-15 | A test run that was cut off is repeated only when a person passes `--rerun-reason`; a tuning run that was cut off is repeated with an automatic, logged reason | Repeat both automatically; stop for both | A second look at a test day is a decision. A repeated tuning run on a finished test day shows nothing new. |
| 2026-12-15 | Ablations with the primary's config reuse its AS runs as their baseline; ablations that would repeat a primary run are refused at the start | Run AS again for every ablation | The runs would be identical, and the ledger refuses the repeat half way through the evaluation. |
| 2026-12-15 | The report claims an improvement only if the block-bootstrap interval excludes zero and the exact one-sided Wilcoxon test on dates has p at most the registered limit; level, limit, seed and resample count are read from the pre-registration; Sharpe changes are differences, never percentages | Either test alone; percentage change | With 8 dates the minute-level interval is not trusted alone. A percentage of a negative Sharpe has no meaning. |
| 2026-12-15 | Two uses of the 1 to 30 s mid forecast are dropped: shifting both quotes, and withdrawing the threatened quote | Search more settings of either | Both only cut the loss by trading less; net per unit traded did not improve consistently (`results/summary/dev_ml_first_look.md`, `dev_defensive_ml.md`). Ranking fills by their own expected result shows a small, more consistent gain (`dev_fill_quality.md`) and is the next candidate. |
| 2026-12-15 | The fill-quality gate (`as.fill_gate`, `.sig` version 3) stays off: a side is quoted only while its predicted net result per fill is good enough | Search more horizons or thresholds; remove the code | It failed the criteria set beforehand in all four settings (run `20261215T223532Z_fill-gate`, stopped early, `results/summary/dev_fill_gate.md`). The loss falls mainly because fewer orders fill, and shuffled labels give changes of similar size. Without the setting, runs are bit-identical to before |

## 14. Timeline

| Milestone | Date | Commit | Notes |
|---|---|---|---|
| Repo initialised | 2026-12-14 | `26cd70d` | README only |
| M0 Scaffold | 2026-12-14 | `c83ea82` | Spec, agents, build tooling, venv, site placeholder; this doc added afterwards |
| M2 L2 book + bench | 2026-12-14 | `3b79b1f` | 0 mismatches on 24 days; ~94M ev/s preliminary; 16× over std::map |
| M1 Data | 2026-12-14 | `2fb7ea6` | 24 days, 2.66B events; 44 tests; independent row-by-row spot check |
| F1 Site v1 | 2026-12-14 | `e1a36d2` | Working-paper site, 8 interactive figures (6 canvas 3D/animated), real dataset figures, Pages deploy; results still placeholders |
| M6 Features | 2026-12-14 | (this commit) | 25-column featdump, bit-identical to Python reference on a real hour; no-lookahead perturbation test; 20.7M rows over 24 days in 92 s |
| M4 Execution sim | 2026-12-15 | (uncommitted) | latency/fees/portfolio/exec_sim, 92 test cases pass; 1 h BTC d1 smoke run: 2,441 fills, ledger and engine checks OK |
| M4 perf + audit fixes | 2026-12-15 | f9d6b0f | L3 replay 0.16M → 4.46M ev/s (level-index key fix), bit-identical; auditor's M4 findings fixed; 106 test cases, ASan clean |
| M5 AS baseline (C++) | 2026-12-15 | (worktree branch) | `strategy_as` + `mmsim` (JSON config, run dir, flat/fill-matched arms); 1 h BTC d1 smoke run; not ticked (dev-day tuning pending) |
| M5 audit fixes | 2026-12-15 | (uncommitted) | Test-day guard and ledger, cancel-first message order, flagged `fill_matched`, whole-minute series, independent inventory PnL; 128 test cases, ASan clean; full-day BTC d1 result unchanged |
| Test-day protection | 2026-12-15 | (uncommitted) | Shared ledger schema, prereg and selection enforced field by field, relabelled files refused; 135 C++ cases (debug and ASan) and 137 pytest cases pass |
| M11 Browser simulator | 2026-12-15 | (uncommitted) | Shared day loop, WebAssembly build, site landing page, Try it on a synthetic market (241,866 events, 1.0 MB, seed 11); bit-identical to native `mmsim` in four configurations; under 0.1 s per run in headless Chrome |
| M5 dev-day tuning, AS only | 2026-12-15 | (uncommitted) | `tune.py`; 264 full-day runs on d1-d4 in 119 min; no eligible setting profitable at base fees (run `20261215T133048Z_tune-as1`) |
| Walk-forward blockers removed | 2026-12-15 | (uncommitted) | bp settings in `mmsim`, validation stage, grid and fill-target checks, dev-ledger rule; 141 C++ cases (debug and ASan) and 160 pytest cases pass; no test day was run |
| M9 part 1: full-day backtest speed and memory | 2026-12-15 | (worktree branch) | Streaming replay, 3.9x faster and 141 MiB instead of 2.7 GB on BTC 2024-12-01 (preliminary), bit-identical; 148 C++ cases pass in debug and ASan. M9 not ticked |
| Audit fixes before the freeze | 2026-12-15 | (worktree branch) | Signal runs bound to the prereg, withheld test-day metrics, fixed dev dates, gap key, full hashes, record of development trials, signal check; after the re-audit, models tied to their fold and a complete trial list; 144 C++ cases (debug and ASan) and 225 pytest cases pass; no test day was run |
| Final evaluation prepared (M7/M8 tooling) | 2026-12-15 | (uncommitted) | `run_walkforward.py`, `wf_adapter.py`, `report.py`; tested end to end on synthetic days with a fake pre-registration, including Ctrl-C, a killed driver and a cut-off test run; power note in `results/summary/power_note.md`. Written for the pre-registration with a model configuration (branch commit `972953d`): 241 pytest cases pass on that branch with these files added; on `main` the 6 driver tests are skipped until it is merged. No test day was run |

## 15. Future work
*Collected as the project progresses.* Initial ideas:
- more venues and symbols;
- contiguous multi-week data (live recorder or paid Tardis) to test regime robustness;
- a reinforcement-learning quoter as a further comparison.
