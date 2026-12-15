# ML-Enhanced Market Making Simulator — Design & Evaluation Report

> This document tells the story of the project: what was built, why it was built that way, how it was tested, and what the results show. **SPEC.md** is the precise build contract (formats, models, milestones). **This file** explains the reasoning and the evidence behind it. Sections fill in as milestones complete. A section marked *Pending (Mn)* has not been reached yet.

**Status:** M0, M1 (data) and M2 (L2 book + bench) complete; M3 (matching engine) and F1 (site) in progress. Last updated 2026-12-14.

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

*Still pending (M3–M4):*
- the **L3 matching engine**:
  - price-time priority;
  - the add, cancel, modify, partial-fill and full-fill semantics;
  - why a dense price ladder with intrusive FIFO lists, an order-ID → pool-index map for O(1) cancel, and a pre-allocated order pool were chosen over `std::map`/`std::list`, with their complexities;
  - the edge-case and differential tests;
- the L2 → L3 reconstruction that puts our quotes into real FIFO queues;
- the event loop;
- the latency, queue-aware fill, fee and inventory models, with their assumptions and how each is justified.

## 7. Strategy & ML
*Pending (M5–M7).* This section will cover:
- the AS implementation and calibration of σ and k;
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

## 14. Timeline

| Milestone | Date | Commit | Notes |
|---|---|---|---|
| Repo initialised | 2026-12-14 | `26cd70d` | README only |
| M0 Scaffold | 2026-12-14 | `c83ea82` | Spec, agents, build tooling, venv, site placeholder; this doc added afterwards |
| M2 L2 book + bench | 2026-12-14 | `3b79b1f` | 0 mismatches on 24 days; ~94M ev/s preliminary; 16× over std::map |
| M1 Data | 2026-12-14 | `2fb7ea6` | 24 days, 2.66B events; 44 tests; independent row-by-row spot check |
| F1 Site v1 | 2026-12-14 | `e1a36d2` | Working-paper site, 8 interactive figures (6 canvas 3D/animated), real dataset figures, Pages deploy; results still placeholders |
| M6 Features | 2026-12-14 | (this commit) | 25-column featdump, bit-identical to Python reference on a real hour; no-lookahead perturbation test; 20.7M rows over 24 days in 92 s |

## 15. Future work
*Collected as the project progresses.* Initial ideas:
- more venues and symbols;
- contiguous multi-week data (live recorder or paid Tardis) to test regime robustness;
- a reinforcement-learning quoter as a further comparison.
