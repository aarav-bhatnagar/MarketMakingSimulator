# ML-Enhanced Market Making Simulator — Specification

**Stack:** C++20 (MSVC), Python 3.14, LightGBM, React + TypeScript + Vite.

## 1. Goal and headline claims

We are building toward two claims. Every bracketed number must come from a logged, reproducible run (see §9):

1. *An event-driven C++ simulator rebuilds the L2 order book from 10M+ updates across BTC and ETH at **[X]M events/s**. It models latency, fees, queue-aware fills and inventory risk.*
2. *Adding LightGBM order-book-imbalance signals to an Avellaneda-Stoikov quoter raises out-of-sample net Sharpe from **[X]** to **[Y]** under walk-forward validation, with block-bootstrap 95% CIs.*

A static website presents the results and an animated replay of the strategy (§10).

## 2. Architecture

```
Tardis .csv.gz ──(python: download, convert)──> data/bin/<SYM>_<DATE>.evt
                                                   │
             ┌─────────────────────────────────────┼──────────────────────────┐
             ▼                                     ▼                          ▼
     bench.exe (events/s)            featdump.exe (features .npy)     mmsim.exe (backtest)
                                                   │                          ▲   │
                                     python: train LightGBM,                  │   ├─> results/*.json, PnL series
                                     walk-forward predict ──> <...>.sig ──────┘   └─> replay clips (--record)
                                                                                         │
                      python: bootstrap, report, export_site ──> site/public/data ──> GitHub Pages
```

Design rules:

- **One feature implementation.** Features are computed only in C++ (`featdump` and `mmsim` share `features.hpp/.cpp`). Python never recomputes them, so training and backtest cannot drift apart.
- **LightGBM is never linked into C++.** Python writes predictions as a timestamped signal stream (`.sig`). `mmsim` applies each value only after a modelled inference latency, so a backtest can never see a prediction before it could exist.
- **Portable core.** `cpp/include` and `cpp/src` use only standard C++20: no `<windows.h>` and no mmap. OS-specific code (fast file I/O, timers) goes only in `cpp/apps/`. This keeps the optional WASM build (M10) possible.
- **Fixed-point everywhere in the engine.** Prices are integer ticks and quantities are integer lots. Doubles appear only in strategy maths and metrics.

## 3. Data

**Source:** Tardis.dev free samples. These need no API key and cover the **1st day of every month**.

- URLs:
  - `https://datasets.tardis.dev/v1/binance-futures/incremental_book_L2/YYYY/MM/01/{SYMBOL}.csv.gz`
  - `https://datasets.tardis.dev/v1/binance-futures/trades/YYYY/MM/01/{SYMBOL}.csv.gz`
- `HEAD` returns 404; use `GET`.
- **Symbols:** `BTCUSDT` and `ETHUSDT` (Binance USDT-M perpetuals).
- **Days:** 12 months, 2024-12-01 → 2025-11-01, for 24 symbol-days. This can be extended backwards if more test days are needed.

Verified raw schemas (2025-11-01, BTCUSDT). Timestamps are **microseconds** since the Unix epoch.

```
incremental_book_L2: exchange,symbol,timestamp,local_timestamp,is_snapshot,side,price,amount
  binance-futures,BTCUSDT,1761955200491000,1761955201326225,true,ask,109557.3,1.256
trades:              exchange,symbol,timestamp,local_timestamp,id,side,price,amount
  binance-futures,BTCUSDT,1761955200015000,1761955200019170,6805858970,sell,109557.2,0.01
```

Semantics:

- In `incremental_book_L2`, `amount` is the **new absolute size** of the level. `amount == 0` deletes the level.
- Rows with `is_snapshot=true` form a full book snapshot. One appears at the start of the day, and more can appear after a reconnect. A snapshot block that follows non-snapshot rows **resets the book**.
- In `trades`, `side` is the aggressor side.

**Caveat (also stated in the README and on the site):** the days are non-contiguous, one per month. Walk-forward therefore runs over a sequence of independent days. The book is rebuilt from each day's opening snapshot, and no state carries over between days.

### 3.1 Binary event file `.evt` (little-endian)

The converter merges book updates and trades for one symbol-day. It sorts them by `local_ts`, which is what a co-located client would see, and **stable-sorts on ties, keeping the original file order**.

```
Header (64 bytes)
  char[8]   magic       = "MMEVT001"
  uint32    version     = 1
  uint32    date        = YYYYMMDD
  char[16]  symbol      (NUL-padded)
  float64   tick_size   (BTCUSDT 0.1, ETHUSDT 0.01: verified from data in M1)
  float64   lot_size    (0.001 for both: verified in M1)
  uint64    n_events
  uint8[8]  reserved

Event (32 bytes) × n_events
  int64     local_ts_us
  int64     exch_ts_us
  int64     qty_lots      (book: new absolute level size; trade: traded qty)
  int32     price_ticks
  uint8     type          0 = book update, 1 = trade
  uint8     side          book: 0 bid, 1 ask; trade: 0 buy aggressor, 1 sell aggressor
  uint8     flags         bit0 = snapshot row, bit1 = last row of a same-(local_ts,type) batch
  uint8     reserved
```

The converter fails loudly in these cases:

- a price or quantity is not an exact multiple of tick or lot (allowing for float tolerance);
- timestamps are negative;
- the book is crossed after a batch completes, beyond a logged tolerance count.

### 3.2 Signal stream `.sig`

```
Header (32 bytes): char[8] "MMSIG001", uint32 version, uint32 date, char[16] symbol
Record (16 bytes): int64 ts_us (local time of the feature snapshot), float32 value, uint32 reserved
```

`mmsim` makes `value` visible at `ts_us + model_latency_us`.

## 4. C++ engine (`cpp/`)

| Module | Responsibility |
|---|---|
| `types.hpp` | `Event`, file headers, `Px`/`Qty` integer types, side enums |
| `event_reader` | Streaming `.evt` reader: a buffered `std::ifstream` in the core, and an optional memory-mapped reader in `apps/` |
| `order_book` | L2 book. A dense ladder (array indexed by `price_ticks − base`) covers a window around mid and recenters when needed. A sorted fallback (`std::map`) holds far levels. Best bid/ask are tracked incrementally. Depth-N queries are supported. **No heap allocation per event** in steady state. |
| `latency` | Order-entry/cancel latency (constant + jitter, seeded `std::mt19937_64`), plus model-inference latency. Feed latency comes from the data (`local_ts − exch_ts`). |
| `exec_sim` | Our resting orders and queue-aware fills (§5). |
| `fees` | Maker and taker fees in bps per fill. Negative maker fees (rebates) are allowed. |
| `portfolio` | Inventory, cash, fees paid, mark-to-mid equity, and a sampled PnL series. |
| `features` | Feature computation on the book and trade flow (§6.1) |
| `strategy_as` | Avellaneda-Stoikov quoter and the ML variant (§6) |
| `sim` | Event loop that wires everything together; optional `--record` of replay clips |

Apps (`cpp/apps/`):

- `bench`: replays `.evt` files through the book only, and the full sim. It reports events/s as the median of 5 runs, with warm cache.
- `featdump`: writes the feature matrix on a fixed sample grid to `.npy`.
- `mmsim`: takes a JSON config, writes results and the PnL series, and has an optional `--record`.

## 5. Execution model and assumptions

Everything is configurable. These are the defaults:

- **Order lifecycle.** The strategy decides at local time `t`. A new order or cancel reaches the exchange at `t + entry_latency` (default 5 ms ± jitter). Until then the old order remains live and can be filled.
- **Queue position.** On arrival at price `p`:
  - `queue_ahead` is the visible size at `p` at that moment (the order joins the back of the queue).
  - Trades at `p` on our side consume `queue_ahead` first, then fill us.
  - Decreases in the level that are not trades are treated as cancels spread uniformly through the queue: `queue_ahead *= new_size / old_size`.
  - Increases go behind us.
- **Trade-through.** If a trade prints through our price, we fill in full at our price.
- **Partial fills** are supported.
- **No self-impact on the book.** Our orders are not inserted into the replayed book, which is a standard assumption for small size. This is documented as a limitation.
- **Fees.** Default Binance USDT-M base tier: maker +2.0 bps, taker +5.0 bps. Sensitivity runs use maker 0 and −0.5 bps. Market making only uses passive orders; the strategy takes liquidity only on an optional inventory-flatten rule, which pays the taker fee.
- **Inventory risk.**
  - There is a hard limit `|q| ≤ q_max`: the quote that would increase exposure is withdrawn.
  - AS skew comes through the reservation price.
  - Inventory left at end of day is marked to mid and charged a configurable taker-fee exit cost.

## 6. Strategies

**AS baseline** (rolling-horizon form):

- mid `s`, inventory `q` (in lots normalised to `q_unit`)
- reservation price `r = s − q·γ·σ²·τ`
- total spread `δ = γ·σ²·τ + (2/γ)·ln(1 + γ/k)`
- quotes `r ± δ/2`, rounded to ticks and never crossing the touch
- `σ` is an EWMA of mid returns (half-life configurable).
- `k` is calibrated per day from the warm-up period's fill intensity `λ(δ) = A·e^{−kδ}`. It is fitted on that day's **first 30 min only**, and that period is excluded from scoring.
- **Requoting** happens when the target price moves ≥ `requote_ticks` or after `max_quote_age_ms`.

**AS + ML:**

- `r' = r + α·ŝ·s`, where `ŝ` is the latest visible predicted forward mid return.
- Option, ablated: `spread_skew`, which widens the side the signal points against by `β·|ŝ|`.
- `α` (and `β`) are tuned on validation days only.

### 6.1 Features (`featdump`, sample grid default 100 ms of local time)

- Order-book imbalance `OBI_n = (Σbid_n − Σask_n)/(Σbid_n + Σask_n)` for n ∈ {1, 3, 5, 10}
- Microprice − mid (in ticks)
- Spread (in ticks)
- OFI (Cont–Kukanov–Stoikov) summed over 100 ms, 1 s, 5 s
- Trade-flow imbalance (signed volume / total) over 1 s, 5 s, 30 s
- Trade count and volume rates
- Realized vol (EWMA) and mid returns over 1 s, 5 s, 30 s
- Time of day (sin/cos)

### 6.2 Labels and model

- The label is the forward mid log-return over horizon `h` (default 1 s; 5 s is also evaluated). It is computed in Python from the `featdump` mid column at `t + h`.
- Samples whose horizon crosses the end of the day are dropped.
- Model: LightGBM regression (L2 objective, or Huber, which is ablated), seeded and deterministic (`deterministic=true`, fixed `num_threads`).
- **Device:** CPU. The PyPI Windows wheel (4.7.0) is built without GPU support. CPU timing is 2M×30 rows × 200 rounds in about 9 s. A GPU build (from source, OpenCL/CUDA) is optional and should only be considered if hyperparameter searches become a bottleneck; if built, it must match CPU results within tolerance.

## 7. Validation protocol (anti-leakage rules)

Days are sorted by date, and each symbol is handled separately (pooled training across symbols is an ablation).

- **Walk-forward:** for test day `d_i` (i ≥ 5):
  - Training uses days `d_1 … d_{i−2}` (expanding).
  - Validation uses `d_{i−1}`. It is used for early stopping, hyperparameters, `α`/`β`, and the AS parameters (`γ`, `requote_ticks`).
  - The test day `d_i` is **touched exactly once** with frozen parameters.
- **Same treatment for the baseline:** AS-only gets the same validation-day grid search over its own parameters, so any improvement isn't just from extra tuning.
- **Within a day:** the first 30 min are the warm-up for k-calibration and EWMA state and are not scored. Feature windows only look backwards, and this is unit-tested by perturbing future events and asserting that past features don't change.
- `backtest-auditor` must review any change to features, labels, splits, fills or metrics.

## 8. Metrics and statistics

- **PnL:** net of fees, mark-to-mid equity sampled every 1 minute of local time. Returns are 1-min equity changes in USDT, which is scale-free for Sharpe.
- **Sharpe:** `mean / std · √525600` (365-day annualization) over the concatenated 1-min PnL changes of all test days.
- **Also reported:** total net PnL, PnL per day, fill count, maker fill ratio, average spread captured, inventory stats (mean |q|, time at limit), max drawdown, and adverse selection (mid move 1 s after fill).
- **Bootstrap:** a stationary block bootstrap (Politis–Romano 1994), 10,000 resamples, with mean block length from the Politis–White (2004) automatic selector. Blocks never span two days.
  - CI for each strategy's Sharpe (percentile and BCa).
  - **Paired** CI for ΔSharpe, using the same resampled indices for both strategies.

## 9. Reproducibility

- Every run writes `results/runs/<timestamp>_<name>/` containing:
  - the config JSON;
  - the git commit hash;
  - the engine version;
  - the input file hashes (size + first/last 1 MB SHA-256);
  - the outputs.
- README and site numbers are filled **only** from such a run directory, and the run ID is cited next to the number.
- Seeds are fixed. Run `bench` on AC power with other heavy apps closed, and report the CPU model (AMD Ryzen AI 9 HX 370) and the compiler (MSVC 14.52 `/O2`).

## 10. Front end (`site/`)

**A — static site (main deliverable).** Built with React + TS + Vite and deployed to GitHub Pages via Actions; `base = /MarketMakingSimulator/`.

- **Results:** headline Sharpe with CI bars, ΔSharpe CI, cumulative PnL per test day, inventory histogram, ablation table, and the bench numbers.
- **Replay theater:**
  - a canvas order-book heatmap (price × time, intensity = size);
  - our bid/ask quotes as lines and fills as markers;
  - an inventory and PnL strip;
  - play, pause, scrub and speed controls;
  - an AS ↔ AS+ML toggle on the same clip.
  - Clips are 2–5 min, recorded by `mmsim --record`.
- **Parameter explorer:** sliders pick from a precomputed grid (entry latency × γ × maker fee × α) and show the resulting Sharpe and PnL.
- **Methodology:** the assumptions from §5 and §7, the limitations, and the data caveat.

**Data contract:** `python/mmml/export_site.py` writes `site/public/data/`:

- `results.json`
- `grid.json`
- `clips/<id>.json`, containing metadata plus base64 or `.bin` arrays

The schema is defined in `site/src/data/types.ts` and kept in sync with the exporter.

**C — optional:** an Emscripten build of the core to `mmsim.wasm`. It runs a bundled ~10-min slice with live sliders in the browser and is labelled slice-only.

## 11. Repo layout

```
SPEC.md CLAUDE.md PROMPT.md README.md docs/PROJECT.md docs/RESEARCH.md build.bat requirements.txt pyproject.toml
cpp/{include/mmsim,src,apps,tests}   external/{doctest,nlohmann}
python/mmml/{data,...}  python/tests   configs/   data/ (gitignored)   results/
site/   .claude/agents/   .vscode/tasks.json
```

## 12. Milestones

Commit and push to `origin/main` at the completion of each milestone.

- [x] **M0 Scaffold.** Docs, agents, `build.bat`, venv, vendored headers, site scaffold. *Accept:* `.\build.bat all` passes; pytest passes; `npm --prefix site run build` passes.
- [ ] **M1 Data.** `mmml.data.download` (resumable, retries, skip-if-present) and `mmml.data.convert` (polars → `.evt`) for 24 symbol-days. *Accept:*
  - the converter unit tests pass;
  - tick and lot sizes are verified from the data;
  - a summary table lists events per file;
  - the total is ≥ 10M events, including at least one BTC and one ETH day.
- [ ] **M2 Book + bench.** `event_reader`, `order_book`, `bench`. *Accept:*
  - doctest covers snapshot reset, level delete, depth queries, and recentering;
  - the book matches a naive `std::map` reference book at every batch end on a full day (randomized checks);
  - `bench` reports events/s over all files.
- [ ] **M3 Execution sim.** `latency`, `exec_sim`, `fees`, `portfolio`. *Accept:* unit tests for
  - queue depletion by trades and cancels;
  - trade-through;
  - partial fills;
  - order-arrival latency (an order can't fill before it arrives);
  - fee arithmetic;
  - inventory limits.
- [ ] **M4 AS baseline.** `strategy_as`, `mmsim` with a JSON config, PnL series output. *Accept:*
  - runs on all days;
  - sanity checks: γ → 0 widens risk-neutrally, a larger γ reduces |q|, zero latency fills more;
  - results are written to the run dir.
- [ ] **M5 Features.** `features`, `featdump`. *Accept:*
  - the no-lookahead perturbation test passes;
  - feature values match a slow Python reference on a 1-hour slice.
- [ ] **M6 LightGBM + walk-forward.** `train.py`, `walkforward.py`, `.sig` writer, AS+ML in `mmsim`. *Accept:*
  - out-of-sample IC/R² is reported per fold;
  - each fold's test day is evaluated exactly once (asserted);
  - `backtest-auditor` review is passed.
- [ ] **M7 Statistics + report.** `bootstrap.py` (tested against known cases, e.g. an i.i.d. normal Sharpe CI), `report.py`. *Accept:* the headline table with CIs and the ablations (h = 1 s / 5 s, OBI-only vs full features, linear regression vs LightGBM, spread-skew on/off, fee scenarios, latency sweep).
- [ ] **M8 Perf + README.** Profile and optimize the book and the event loop, then fill the README with the bench numbers and Sharpe results (with run IDs).
- [ ] **M9 Site.** Exporter, Results, Replay theater, Parameter explorer, Methodology, Pages workflow. *Accept:* the public URL loads, the numbers match `results/summary`, and clips play smoothly at 60 fps.
- [ ] **M10 (optional) WASM.** Emscripten build of the core and the in-browser sim page.
