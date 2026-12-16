# ML-Enhanced Market Making Simulator — Specification

**Stack:** C++20 (MSVC), Python 3.14, LightGBM, React + TypeScript + Vite.

## 1. Goal and headline claims

**Outcome (2026-12-16).** Claims 1 and 2 are met, with the numbers in `results/summary/benchmarks.md`. Claim 3 is not: the final test shows no improvement (`results/summary/walkforward_report.md`). A separate study confirmed a LightGBM volatility forecast (`results/summary/final_volatility.md`).

We built toward three claims. Every bracketed number must come from a logged, reproducible run (see §9):

1. *An event-driven C++ simulator rebuilds the L2 order book from 10M+ updates across BTC and ETH at **[X]M events/s**. It models latency, fees, queue-aware fills and inventory risk.*
2. *A price-time-priority L3 matching engine (add, cancel, modify, partial and full fills, O(1) cancel by order ID, pooled allocation) processes **[N]M orders/s**, with p50/p99 add-order latency of **[a]/[b] ns**. It is benchmarked on order flow derived from real BTC/ETH data, with before/after numbers for each optimisation.*
3. *Adding LightGBM order-book-imbalance signals to an Avellaneda-Stoikov quoter raises out-of-sample net Sharpe from **[X]** to **[Y]** under walk-forward validation, with block-bootstrap 95% CIs.*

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
- **Portable core.** `cpp/include` and `cpp/src` use only standard C++20: no `<windows.h>` and no mmap. OS-specific code (fast file I/O, timers) goes only in `cpp/apps/`. This is required for the WASM build (M11).
- **Fixed-point everywhere in the engine.** Prices are integer ticks and quantities are integer lots. Doubles appear only in strategy maths and metrics.

## 3. Data

**Source:** Tardis.dev free samples. These need no API key and cover the **1st day of every month**.

- URLs:
  - `https://datasets.tardis.dev/v1/binance-futures/incremental_book_L2/YYYY/MM/01/{SYMBOL}.csv.gz`
  - `https://datasets.tardis.dev/v1/binance-futures/trades/YYYY/MM/01/{SYMBOL}.csv.gz`
- `HEAD` returns 404; use `GET`.
- **Symbols:** `BTCUSDT` and `ETHUSDT` (Binance USDT-M perpetuals).
- **Days:** 12 months, 2024-12-01 → 2025-11-01, for 24 symbol-days. The day list is **frozen** (no extending it until the CI looks better; see §7.1). Only 1st-of-month days are available, some of them weekends: this is a sample-selection caveat.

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

Verified across all 24 days in M1 (`results/summary/data_summary.md`):
- **2,664,257,228 events** (2,576,858,996 book rows and 87,398,232 trades), 71.6M–219.1M per day.
- No `local_timestamp` or `timestamp` inversions in any source file. Feed latency (`local − exch`) is never negative; p50 is 2.6–3.7 ms and p99 is 5.5–13.9 ms.
- **Mid-day snapshot resets are common:** 1–7 blocks per day, each about 2,000 rows (≈1,000 levels a side).
- **Trades can arrive before the first book snapshot** (the book starts 0.7–2.0 s after midnight). The engine skips trades until a book exists.
- Level deletes (`amount == 0`) are 15–21% of BTC book rows and 4–9% of ETH book rows.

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
- nulls, unknown sides, a wrong symbol, non-positive prices or zero-size trades.

The crossed-book check is done in C++ (`validate`, M2), not in the converter: it needs a full book rebuild. It found 0 crossed books on all 24 days.

The converter is written with **pyarrow** (not polars). It spills to disk and does one stable argsort on `local_ts`, which keeps peak memory at about 5.4 GiB on the largest day.

### 3.2 Signal stream `.sig`

Version 2 (current; written by `python/mmml/ml/sigio.py`, read by `mmsim::SigStream` in `cpp/include/mmsim/sig_stream.hpp`). Little-endian. The first 32 bytes are the v1 header unchanged.

```
Header (128 bytes)
  char[8]   magic            = "MMSIG001"
  uint32    version          = 2
  uint32    date             = YYYYMMDD
  char[16]  symbol           (NUL-padded)
  int64     horizon_us       label horizon of the model
  int64     model_latency_us producer's nominal latency (provenance only)
  uint64    n_records        must equal (file_size - 128) / 16
  char[32]  model_id         (NUL-padded ASCII, e.g. "BTCUSDT_20250601")
  uint8[32] model_sha256     raw SHA-256 of the serialised model
  uint8[8]  reserved
Record (16 bytes) × n_records
  int64     ts_us            local time T of the feature snapshot (unshifted), non-decreasing, >= 0
  float32   value            s_hat, predicted forward mid log-return over horizon_us (finite)
  uint32    reserved
```

Version 3 holds the fill-quality predictions of §6 (`mmml.ml.sigio.write_sig_v3`). The header is that of version 2 with `version` = 3 and the number of distances K (uint32, 1 to 64) in the first 4 reserved bytes. K increasing float32 distances in bp follow, then records of 16 + 8K bytes: int64 `ts_us`, float32 mid at `ts_us` in ticks, uint32 reserved, float32 bid[K], float32 ask[K]. `value()` is 0 for such a file. The visibility and freshness rules below are the same. Test days accept version 2 only.

Version 1 (`mmml.data.evt.write_sig`, still written by `walkforward`, still readable) is the 32-byte header alone. `python -m mmml.ml.sigio from-run RUN_DIR` re-wraps a run's v1 files as v2 with the model metadata, after checking them against the fold hashes.

**Visibility:** `visible_ts = ts_us + model_latency_us`, where the latency is the **consumer's** configured value (so one file serves a whole latency sweep; `mmsim` logs the value it used). `SigStream::advance_to(t)` consumes only records with `visible_ts <= t` (the boundary is inclusive and unit-tested). Writers must never pre-shift `ts_us`, or the latency would be applied twice. Staleness is measured from the feature time: `stale(t, max_age) = !valid || t - ts_us > max_age`.

**Day/symbol check:** backtests load with `SigStream::load(buf, latency, expected_date, expected_symbol)` (or `load_sig_file` with the same arguments), which fails on a header for another day or symbol. The unchecked overload is for tools and tests only. `sigio from-run` refuses a fold unless `max(train_dates) < val_date < test_date` and the model file hashes to the fold's `model_sha256`.

**Freshness gate (AS+ML):** the default max age is one feature grid step plus the model latency, `sig_default_max_age_us(latency) = 100 ms + model_latency_us`. AS+ML may use `value()` only when `fresh(t, max_age)` holds; otherwise it quotes as plain AS (`α·ŝ` term = 0). After a reconnect gap the pre-gap value therefore stops being used at `ts_us + max_age`.

## 4. C++ engine (`cpp/`)

| Module | Responsibility |
|---|---|
| `types.hpp` | `Event`, file headers, `Px`/`Qty` integer types, side enums |
| `event_reader` | Streaming `.evt` reader: a buffered `std::ifstream` in the core |
| `event_source` | Where the day loop gets its events: consecutive chunks in file order, from a file (`apps/evt_stream.hpp`) or a memory buffer (tests, WASM). Trades-first grouping and gap detection work across chunk boundaries. `mmsim` scans the file once (gaps, last event time, date check), then replays it. |
| `order_book` | L2 book. A dense ladder (array indexed by `price_ticks − base`) covers a window around mid, by default 2^21 ticks. That size is needed because Binance diff streams update the full depth: a narrow 2^15 window sent 6% of updates to the far store. It recenters when needed. Two-level bitmaps per side find the next best level. A sorted flat `std::vector` with reserved capacity holds far levels, with no node allocation. **Snapshot rule:** only book rows drive the reset; trade rows never start or end a snapshot block. Best bid/ask are tracked incrementally. Depth-N queries are supported. **No heap allocation per event** in steady state. |
| `order_pool` | Fixed-capacity pool of `Order` nodes with an index-based free list. No `new`/`delete` per order; nodes are reused. |
| `id_map` | Open-addressing flat hash map from order ID to pool index, pre-sized. Gives O(1) cancel and modify lookup without per-insert allocation. Phantom orders are not in it: `l3_synth` reaches them by pool index. |
| `matching_engine` | **L3 price-time-priority matching engine** (§4.1). |
| `l3_synth` | Turns the replayed L2 deltas and trade prints into L3 order flow ("phantom" exchange orders) for the matching engine (§5). |
| `latency` | Order-entry/cancel latency (constant + uniform jitter keyed on (seed, day, our message sequence number) with an own integer mapping, per A1-S10; arrivals never reorder our messages), plus model-inference latency (default 1 ms). Feed latency comes from the data (`local_ts − exch_ts`). |
| `exec_sim` | Our orders live as real orders in the matching engine's FIFO queues, so fills are queue-aware by construction (§5). |
| `fees` | Maker and taker fees in bps per fill. Negative maker fees (rebates) are allowed. |
| `portfolio` | Inventory, cash, fees paid, mark-to-mid equity, and a sampled PnL series. |
| `features` | Feature computation on the book and trade flow (§6.1) |
| `strategy_as` | Avellaneda-Stoikov quoter and the ML variant (§6) |
| `sim` | Event loop that wires everything together; optional `--record` of replay clips |

Apps (`cpp/apps/`):

- `bench`: replays `.evt` files through the book only, and the full sim. It reports events/s as the median of 5 runs, with warm cache.
- `mebench`: matching-engine benchmarks.
  - Throughput in orders/s on (a) synthetic flow and (b) L3 flow from real `.evt` data.
  - Per-operation latency (add, cancel, modify, aggressive match) as p50, p99 and p99.9, measured with a per-op `__rdtsc` timer harness with the timer overhead subtracted.
  - Google Benchmark microbenchmarks (vendored in `external/benchmark`, compiled by `build.bat`).
  - Versions are compared before and after optimisation (§4.2).
- `featdump`: writes the feature matrix on a fixed sample grid to `.npy`.
- `mmsim`: takes a JSON config, writes results and the PnL series, and has an optional `--record`.

### 4.1 Matching engine (L3)

**Semantics**
- **Price-time priority:** best price first, then FIFO within a price level.
- **Operations:**
  - `add_limit(id, side, px, qty)`: if it crosses, it matches against the opposite side across as many levels as needed (partial or full fills), and any remainder rests;
  - `add_market(side, qty)`: matches as far as liquidity allows, and the remainder is reported as unfilled;
  - `cancel(id)`;
  - `modify(id, new_px, new_qty)`: reducing the quantity at the same price **keeps** priority, while a price change or a quantity increase **loses** it (cancel + re-add), as on real exchanges.
- **Errors are values, not exceptions:** `Status::{Ok, UnknownId, DuplicateId, InvalidQty, InvalidPrice}`.
- **Fills** are reported through a non-allocating callback or listener: (maker id, taker id, px, qty, maker remaining).

**Data structures and complexity**

| Structure | Choice | Complexity |
|---|---|---|
| Price levels | Dense array ("ladder") indexed by `px − base` over a window around mid; each level is an intrusive doubly-linked FIFO of pool indices, with head, tail, total qty and order count | add O(1); access a level O(1) |
| Best price | Kept incrementally. When the best level empties, the engine scans to the next non-empty level, with a bitmap of non-empty levels for fast find-first. | Amortised O(1) |
| Order lookup | `id_map`: order ID → pool index | O(1) cancel and modify |
| Memory | `order_pool` is pre-allocated; levels are pre-allocated; nothing is allocated in steady state | — |

Prices outside the window trigger a recenter, which is rare and counted.

The **v0 reference implementation** uses `std::map<Px, std::list<Order>>` + `std::unordered_map<id, iterator>`. It serves both as the correctness oracle (randomized differential tests) and as the "before" benchmark.

**Edge-case tests (doctest):**
- an empty book (market order, cancel, best-price queries);
- a crossing limit order;
- a match sweeping several levels;
- a partial fill of the last maker;
- a full fill that empties a level and moves the best price;
- cancelling an unknown ID, or one already filled;
- a duplicate ID;
- zero or negative quantity;
- FIFO order within a level;
- modify keeping or losing priority;
- recentering.

The **randomized differential test** runs millions of random operations on both the optimised engine and v0 and checks that fills and book state are identical.

### 4.2 Benchmark methodology

- Release build (`/O2`); a warm-up phase; the median of ≥ 5 repetitions; the CPU, compiler and flags are reported.
- **L2 replay:**
  - Each file is preloaded one at a time, because the days are 2.4–7 GB each.
  - A run's total is the sum of its per-file times. The headline is total events ÷ the median run total.
  - The `apply`, `apply+query` and `apply+io` modes are reported separately, with `apply+io` measured on a warm OS cache.
  - Headline numbers are measured only on an idle machine on AC power.
- Per-op latency uses `__rdtsc` around each operation. The TSC frequency is calibrated against `steady_clock`, and the empty-timer overhead is measured and subtracted. Results are reported in ns as p50, p99 and p99.9.
- Every optimisation is summarised in `docs/PROJECT.md` §9 with before and after throughput.
- **Undefined-behaviour checks:** `.\build.bat asan` builds and runs the test suite with `/fsanitize=address`.

## 5. Execution model and assumptions

Everything is configurable. These are the defaults:

- **Order lifecycle and the two clocks (audit A1-B1).** The strategy observes market events and decides on **local** time. Our orders interact with the market on **exchange** time.
  - A new order or cancel decided at local `t` gets `arrive_exch_ts = t + entry_latency` (default 5 ms, jitter that never reorders our own messages; the latency sweep reaches ≥ 50 ms).
  - A market event `e` can fill our order only if `e.exch_ts ≥ order.arrive_exch_ts`. A cancel takes effect for `e` only if `e.exch_ts ≥ cancel.arrive_exch_ts`; until then the old order can still be filled.
  - Fill reports reach the strategy at the filling event's `local_ts`.
  - Tests: a trade with `exch_ts < arrive_exch_ts` never fills us, even if its `local_ts` is later; a trade with `exch_ts < cancel.arrive_exch_ts` still fills an order we have "cancelled".
- **Post-only orders (A1-S3).** Quotes are post-only (Binance GTX). An order that would cross the touch at `arrive_exch_ts` is rejected and counted; it never gets maker treatment.
- **Queue position by L3 reconstruction** (`l3_synth` + `matching_engine`). The matching engine holds two kinds of order at each level: *phantom* orders that represent exchange liquidity, and our own orders, all in one FIFO.
  - An **L2 level update** sets the exchange size at `p` to `X`. If the phantom volume at `p` is `V`:
    - when `X > V`, the increase `X − V` is phantom volume. Depth diffs are batched (the window is measured from the data), so if our order arrived inside the update's window `(E_prev, E]`, a time-weighted fraction `(a − E_prev)/(E − E_prev)` of the increase goes **ahead** of us and the rest behind (A1-B3). The `pessimistic` option puts all of it ahead. The share of fills that depend on this split is reported;
    - when `X < V`, `V − X` is cancelled from phantom orders according to the **cancel-position model**. The default is `uniform` (volume-weighted random, seeded), which equals pro-rata in expectation. The sensitivity options are `front` (cancels come from the front of the queue: optimistic for us) and `back` (cancels come from behind us: pessimistic). (Labels corrected by audit A1-S1.) Test: 10 lots ahead, us, 10 behind; a decrease of 5 leaves 5 ahead under `front` and 10 ahead under `back`.
    - A snapshot rebuilds all phantom levels. **Reconnect gaps (A1-S4):** a gap runs from the last non-snapshot book row before a mid-day snapshot to the end of that snapshot block. In a gap all our orders are cancelled, no fills happen and no features are sampled. *Approximation (disclosed, audit M4):* the gap is found from the snapshot that ends it, and our orders are cancelled at the gap start with no latency and no fills. A live system would not know at once that it was disconnected, and its orders could fill while it was blind, so this is optimistic. After the snapshot our orders would rejoin at the **back** of the level. Gap time per day and the scoring minutes lost are reported.
  - A **trade print** at `p` with aggressor side `a` is replayed as a marketable order of the printed quantity against side `¬a`. It consumes FIFO through phantom orders and ours, so **we fill only after the volume ahead of us has traded**. A trade at a price *through* our level fills us before it reaches the worse price.
  - **Reconciliation.** Trades reduce `V` directly, so the next L2 update for that level does not double-count the trade.
  - **Trade/depth reconciliation on exchange time (A1-B2).** A depth update with event time `E` already includes trades with `exch_ts ≤ E`. The sim keeps `last_depth_exch_ts[side][px]`. A trade with `trade.exch_ts ≤ last_depth_exch_ts` at its level is "already reflected": the preceding decrease that covered it is re-attributed from a (uniform) cancel to front-of-queue consumption, so the trade volume is never counted twice and never moves us forward. Within an equal-`local_ts` group, trades are processed before book rows for matching. Test: a depth decrease followed by a trade with `trade.exch_ts ≤ depth.exch_ts` gives the same fill quantity as the trade-first ordering.
  - **Crossing without a print (A1-S2).** If the exchange's opposite best reaches our resting price with no trade print, we are filled as maker for `min(our qty, crossing level qty)` at our price. The share of fills from this rule is reported.
  - **Random numbers (A1-S10).** Separate RNG streams per purpose. Cancel draws are keyed on `hash(seed, day, side, px, event_index)` so both arms see the same draw for the same market event; jitter is keyed on `(seed, day, our message sequence number)`, and the sequence and our order ids restart every day, so a day's draws never depend on the days replayed before it. Own uniform mapping (no `std::` distributions, which are implementation-defined). ΔSharpe is reported over ≥ 5 sim seeds.
    - **Approximation (disclosed, audit M4).** Common random numbers across arms are only approximate: the draw for a market event is the same, but it is mapped to an order by scaling with the phantom volume at that level (`uniform_below(h, V)`), and `V` and the FIFO contents depend on each arm's own fills and placements. After the arms' orders first diverge at a level, they can pick different phantom orders for the same event.
  - **M4 implementation details (exec_sim; flagged for `backtest-auditor`).**
    - An order joins the engine (back of its level) just before the first market event with `exch_ts ≥ arrive_exch_ts`. An order already in the engine but not eligible for a trade print (`exch_ts < arrive`, or `≥ cancel arrival`) is pulled out for that print and re-inserted at the same queue position. A not-yet-arrived order that an opposite book update would cross goes back to pending (post-only re-check at arrival).
    - A cancelled order stays fillable by lagging prints (`exch_ts < cancel arrival`) for `cancel_hold_us` = 50 ms of local time after its cancel arrived, then is removed.
    - `E_prev` in the A1-B3 split is the exchange time of the previous depth batch (stream-wide). An update with `E < a` (our order was activated by an earlier-arriving event) puts the whole increase ahead.
    - A1-B2 re-attribution: an already-reflected trade consumes no phantom volume. If the covering depth decrease was recorded while our order rested at the level, our position is set to `max(0, A_before − front_consumed − c_ahead·(d−r)/d)` (front consumption replaces the cancel's ahead share; phantom moved front → back) and we fill `min(our qty, r − A_before)`. Without such a record the print walks the level's FIFO virtually (phantom ahead of us rotates to the back; we fill once the volume ahead has traded). Our orders at better prices fill first (trade-through).
    - A1-B2 records (audit M4 fix): one record per recorded decrease. An already-reflected print uses the earliest unconsumed record at its level with `record.exch_ts ≥ trade.exch_ts`, then the next while print volume remains (a later depth update at the level no longer hides the covering decrease). If the level had a decrease with `exch_ts ≥ trade.exch_ts` but no record matches (consumed or lost), nothing is rotated (`reflected_no_record`, conservative). Records: 32 slots; a slot is reusable once consumed, older than 1 s of exchange time, or its order left the level; evicting a live record is counted (`rec_overflow`).
    - Prints that would have reached an order already removed (hold expired, or the cancel arrived before activation) while `arrive ≤ exch_ts < cancel arrival` are counted as `dropped_prints` and reported.
    - A1-B3 with several of our orders at one level: each order k gets its own desired ahead amount `a_k`. With FIFO = id order, `c_k = max(a_1..a_k)` and `c_k − c_{k−1}` is placed directly ahead of order k.
    - Order size is the caller's choice in M4 (the A1-N4 cap is applied by the M5 strategy).
  - **Order size (A1-N4).** Order quantity is a fixed notional, capped at 5% of the median touch quantity; the actual ratio is reported.
- **Partial fills** come out of the FIFO matching naturally.
- **Visibility.** Features and the strategy see only the **exchange** L2 book (phantom volume), never our own orders. Our resting orders take part in matching, but they do not move the replayed exchange book. That means there is no market impact beyond queue displacement, which is a documented limitation and reasonable for small size.
- **Fees.** Default Binance USDT-M base tier: maker +2.0 bps, taker +5.0 bps. Sensitivity runs use maker 0 and −0.5 bps. Market making only uses passive orders; the strategy takes liquidity only on an optional inventory-flatten rule, which pays the taker fee.
- **Inventory risk.**
  - There is a hard limit `|q| ≤ q_max`: the quote that would increase exposure is withdrawn.
  - AS skew comes through the reservation price.
  - **End of day (A1-S9).** Inventory left at the end of the day pays the taker fee **plus** the cost of walking the replayed book for `|q|`. That cost is booked inside the last 1-min return of the day, so it enters the Sharpe series (M5 books the exit cost, fees included, into the day's last 1-min return). The exit starts with `begin_liquidation(t)`: cancels go through the normal cancel latency (orders can still fill until they arrive) and new submits are rejected; the replay continues, then the book walk runs. Volume beyond the levels walked (shortfall) is priced `liq_shortfall_penalty_bps` = 50 bps worse than the last level walked. Scoring starts flat at warm-up end (t0 + 30 min). Sharpe is also reported with inventory marked at the liquidation side.

### 5.1 Execution mode (`parent_exec.hpp/.cpp`, `mmsim` arm `execution`)

Parent orders that must be done anyway. The question is what they cost, not what quoting earns.

- **Schedule.** A parent arrives every `interval_ms` after the warm-up, buy or sell by a seeded coin (or alternating), with a fixed notional (default 1,000 USDT at the arrival mid, in whole lots) and a hard deadline `deadline_ms`. Parents do not overlap, so each is an independent trade from flat. Arrival times, sides, sizes and arrival mids do not depend on the policy, so runs are paired. A parent that would arrive in a reconnect gap is not started.
- **Decisions** are taken on the 100 ms grid plus the model latency, the first moment at which a forecast stamped on the grid is visible (§3.2), and again when a cancel is confirmed. All policies share this grid. A decision made with a value that was not yet visible is counted and fails the run.
- **Policy** (`execution` section of the config). `cross`: a market order at arrival. `rest`: a post-only order at the touch. It is moved when the touch is more than `repeg_bps` away from it, and replaced by a market order at the deadline, after `give_up_ms`, or once the mid has moved `stop_bps` against the parent. With `signal` = `imbalance` (top of book, read at the decision) or `forecast` (`.sig`), let x be the signal times the side, positive when the price is expected to move against the parent. Then `x >= cross_at` crosses, and `x <= -wait_at` keeps the order out of the book and delays every crossing except the one at the deadline.
- **Resting orders** go through `ExecSim` without any change: same queue, latency, cancel models and maker fee.
- **Crossing** walks the replayed book as it stands at the exchange arrival of the market order, taker fee on every level. `cross_book` = `before` (default) uses the last depth message before the arrival, like the activation of resting orders; `after` uses the first one that covers it. The walk removes no liquidity.
- **No double execution.** Nothing new is sent while an earlier order could still fill.
  - Move: cancel, wait for the `Cancelled` report (cancel arrival + `cancel_hold_us`), submit what is left.
  - Cross with an order out: the cancel arrives at C, its confirmation is back at C + `ack_latency_us`, and the market order arrives one entry latency later. Its price levels are those at that arrival. Its quantity is what is left when `ExecSim` closes the old order, because a live confirmation already counts every earlier fill, including those whose print reaches us later.
- **Deadline.** The last decision is taken early enough for this round trip, so the crossing arrives by the deadline. Only a gap can make a parent late.
- **Output.** `parents.csv`, one row per parent: side, arrival mid, average price, maker and taker quantity, fees, time to complete, all-in cost in bp against the arrival mid with fees (maker 2 bp, taker 5 bp), reason for crossing. The rows must add up to the portfolio (position, cash, fees).
- The arm runs on development days only; `jitter_us` must be 0.
- **Study.** `scripts/execution_sim_study.py`; results in `results/summary/dev_execution_sim.md`.

## 6. Strategies

**AS baseline** (rolling-horizon form):

- mid `s`, inventory `q` (in lots normalised to `q_unit`)
- reservation price `r = s − q·γ·σ²·τ`
- total spread `δ = γ·σ²·τ + (2/γ)·ln(1 + γ/k)`
- quotes `r ± δ/2`, rounded to ticks and never crossing the touch
- `σ` is an EWMA of mid returns (half-life configurable).
- `k` is calibrated per day from the warm-up period's **market trade prints' distance to mid**, `λ(δ) = A·e^{−kδ}` (not from our own fills, so no trading is needed in the warm-up). It is fitted on that day's **first 30 min only**, and that period is excluded from scoring.
- **Requoting** happens when the target price moves ≥ `requote_ticks` or after `max_quote_age_ms`.
- **Settings in basis points.** Ticks are not comparable across days because the price level moves, so `γ`, the requote threshold and the extra half-spread can be given as `as.gamma_bp` (1/(bp·q_unit)), `as.requote_bps` and `as.extra_half_spread_bps` instead of `as.gamma`, `as.requote_ticks` and `as.extra_half_spread_ticks`.
  - `run_day` converts them once, with the mid `s₀` (in ticks) of the decision that ends the warm-up and starts quoting, so nothing later is used: `ticks_per_bp = s₀·10⁻⁴`, `γ = gamma_bp / ticks_per_bp`, `requote = max(1, requote_bps · ticks_per_bp)`, `extra = extra_bps · ticks_per_bp`.
  - The converted values are not rounded. They are doubles in the quote math, and only quote prices are rounded to ticks. Prices are whole ticks, so a requote threshold below 1 tick would act as 1 tick; the minimum makes this explicit, and `requote_bps = 0` means 1 tick.
  - Giving both forms of one setting is an error (exit code 2). A `null` in the config counts as not given. With `extra_half_spread_bps`, the `fill_matched` search runs in bp up to `fill_matched.max_extra_bps` (default 100), which replaces `max_extra_ticks`.
  - `summary.json` → `quote_settings` holds the mid, the bp values (null if given in ticks) and the resulting tick values.
- **M5 implementation details (strategy_as / mmsim; flagged for `backtest-auditor`).**
  - **Model latency resolution.** Feature rows and decisions share this 100 ms grid, so a signal stamped T is first used at the decision T + 100 ms for every model latency from 1 µs to 100 ms: the runs are identical (unit-tested). A latency sweep inside that range says nothing about latency; only values above 100 ms differ, in steps of 100 ms. Latency 0 would use the signal at T itself and is not a realistic setting.
  - Units: prices in ticks; σ² is the variance rate of the mid in ticks²/s (debiased EWMA of Δmid²/Δt over `decision_ms` grid samples, a gap or invalid book restarts the return chain); τ in seconds; `q_unit` = the order size.
  - Decisions happen on the local-time grid T = k·`decision_ms` (default 100 ms) with the state after every event with `local_ts ≤ T`; orders are decided at T (arrival T + latency). One order per side.
  - k: OLS of ln N(dist ≥ d) on d over half-tick bins of the warm-up prints' distance to the exchange mid before their `local_ts` group, using bins with ≥ `k_min_count` prints and d ≤ `k_fit_max_ticks` (default 20); fallback `k_default`. The warm-up ends at first event + 30 min rounded up to a whole minute; scoring and the 1-min series start there, flat.
  - Inventory: a side is withdrawn when one more fill would put |q| over q_max (`q_max_units`·q_unit); a new order is also blocked unless position + every working order on that side (incl. cancels in flight) + the order ≤ q_max, so max |q| ≤ q_max always holds.
  - Spread capture uses the exchange mid before the filling `local_ts` group; adverse selection uses the mid at the first grid time ≥ fill + 1 s.
  - ML hook: `signal_ticks` = ŝ·s/tick, so `r' = r + α·signal_ticks` is the formula above in ticks. Spread skew adds β·|signal_ticks| to the ask when the signal is positive and to the bid when it is negative.
  - Message order: at each decision the cancels of both sides are sent before any submit. All our messages share one FIFO (an arrival is never earlier than the previous message's), so otherwise a slow submit on one side would delay the other side's cancel. A submit can still delay a cancel of a later decision when `entry_latency` exceeds `cancel_latency` by more than `decision_ms`. Latency sweeps therefore move entry and cancel latency **together**.
  - 1-min series: samples fall on whole minutes. If the book is invalid at the warm-up end, quoting starts at the first valid grid time and the next sample is the next whole minute (equity is 0 before the start). At the end of the day, a tail shorter than 59 s after the last whole-minute sample is merged into the previous interval, so the exit cost is always inside a return of at least 59 s.
  - Decomposition check: inventory PnL is accumulated during the run as Σ position × Δmid over every grid step and fill, not as a residual. `spread capture + inventory − maker fees − exit cost` must equal the equity change within 1e-6·(1 + |PnL| + |fees|); otherwise `mmsim` exits with code 3.

**AS + ML:**

- `r' = r + α·ŝ·s`, where `ŝ` is the latest visible predicted forward mid return, used only while `fresh(t, 100 ms + model_latency_us)` holds (§3.2); a stale signal gives `ŝ = 0`.
- Option, ablated: `spread_skew`, which widens the side the signal points against by `β·|ŝ|`.
- `α` (and `β`) are tuned on validation days only.

**Fill-quality gate** (development study only, off by default; `as.fill_gate`, `mmml.ml.fill_quality`):

- A model predicts the net result in bp of a fill of our bid or our ask after H seconds: entry at our price, exit at the mid, less the 2 bp maker fee. It is trained on the fills of plain AS runs of earlier days, with features from the last grid row at least 200 ms before the fill. Directional features are turned by side.
- The distance of our price from the mid is a feature. It depends on the inventory, so the `.sig` (version 3) holds predictions at fixed distances and `mmsim` interpolates at its own target price.
- A side is withdrawn when its prediction is below `min_net_bp` and quoted again at `min_net_bp + hysteresis_bp` or above. When |q| > `reduce_frac`·q_max (default 0.5), the side that reduces |q| is always quoted.
- Without a fresh prediction both sides are quoted as in plain AS, and the state returns to "quoted".
- Without `as.fill_gate` nothing changes. The key is not part of the default config, so a test-day run refuses it unless the pre-registration has it. `alpha` and `beta` must be 0.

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

### 6.2 Labels and model

- The label is the forward mid log-return over horizon `h` (default 1 s; 5 s is also evaluated). It is computed in Python from the `featdump` mid column at `t + h`.
- Samples whose horizon crosses the end of the day are dropped.
- Model: LightGBM regression (L2 objective, or Huber, which is ablated), seeded and deterministic (`deterministic=true`, fixed `num_threads`).
- **Device:** CPU. The PyPI Windows wheel (4.7.0) is built without GPU support. CPU timing is 2M×30 rows × 200 rounds in about 9 s. A GPU build (from source, OpenCL/CUDA) is optional and should only be considered if hyperparameter searches become a bottleneck; if built, it must match CPU results within tolerance.

## 7. Validation protocol (anti-leakage rules)

Days are sorted by date, and each symbol is handled separately (pooled training across symbols is an ablation).

- **Walk-forward:** for test day `d_i` (i ≥ 5):
  - Training uses days `d_1 … d_{i−2}` (expanding).
  - Validation uses `d_{i−1}`. It is used for early stopping, hyperparameters, `α`/`β`, and the AS parameters (`γ`, the requote threshold and the extra half-spread).
  - For i ≥ 6, `d_{i−1}` was the previous fold's test day. It is tuned on only after its own test runs have finished (`--stage validation`, §7.1).
  - The test day `d_i` is **touched exactly once** with frozen parameters.
- **Same treatment for the baseline:** AS-only gets the same validation-day grid search over its own parameters, so any improvement isn't just from extra tuning.
- **Within a day:** the first 30 min are the warm-up for k-calibration and EWMA state and are not scored. Feature windows only look backwards, and this is unit-tested by perturbing future events and asserting that past features don't change.
- **Sampling instant (A1-S5).** The feature row at grid time `T` is the state after every event with `local_ts ≤ T` and none with `local_ts > T`. The `.sig` `ts_us` is `T`. No samples are taken inside a snapshot block or a reconnect gap, and labels whose `(T, T+h]` intersects a gap are dropped. The perturbation test changes a book row **and** a trade at `T+1 µs` and at exactly `T`. `mmsim` never applies a signal before `ts_us + model_latency_us` (default 1 ms, measured; a sweep is informative only above 100 ms, see §6).
- **One model per fold (A1-S7).** The test-day model is exactly the model whose validation predictions tuned `α`; there is no refit. LightGBM hyperparameters are fixed **globally on the dev days** (§7.1); per fold, only early stopping and the strategy grids use `d_{i−1}`. Both arms get the same number of configurations, and both grids include the extra half-spread, so either arm can widen its quotes. AS+ML spends part of its budget on `α` (and `β`); AS spends the same number on a finer grid of widths. Every AS+ML configuration with `α = β = 0` is also in the AS grid. `configs/prereg.json` lists both grids, and unequal counts are refused.
- **Scalers (A1-N2).** The linear ablation fits its scaler and winsorisation on training days only. LightGBM determinism also sets `seed`, `bagging_seed`, `feature_fraction_seed` and `force_col_wise=true`.
- **Overlapping labels (A1-N1).** With 100 ms sampling and h = 1 s / 5 s, labels overlap 10× / 50×, so per-fold IC standard errors use HAC or block methods.

### 7.1 Dev days, pre-registration and the test ledger (A1-B4, A1-B5)

- **Dev days.** Days `d_1 … d_4` of each symbol are the fixed dates 2024-12-01, 2025-01-01, 2025-02-01 and 2025-03-01, never positions in a file list: a missing file or another `--min-test-index` stops the run. They are never test days. All four were used for development. `d_3` served for early stopping, hyperparameters and strategy comparisons, and `d_4` for evaluating every development model and for the same comparisons, so neither counts as held out. All development (fill debugging, feature choice, `h`, grids, `q_max`, order size, σ half-life, τ, the k method, model latency) uses only those days.
- **Pre-registration.** Before the first test-day run, `configs/prereg.json` is frozen and its hash is recorded in every run dir. It lists the day list, the primary configuration, the model configuration (with its hyperparameters and seed), the grids of both arms, the simulation seeds, the claim rule, every development trial, the model latency, order size, `q_max`, the k method and the primary metric.
- **Primary comparison.** Exactly one comparison carries the headline claim and its CI: h = 1 s, full features, LightGBM, no spread skew, base fees, 5 ms entry latency. The claim needs **both** tests: the lower end of the 95% studentized block-bootstrap interval of ΔSharpe (§8) is above 0, **and** the exact one-sided Wilcoxon signed-rank test on the daily ΔPnL values (one per calendar date, 8 dates) has p at or below the registered limit (at most 0.05). If only one holds, the result is reported as not established. Every other variant (model, horizon, feature set, latency, fees, seed) is an ablation: secondary, listed in the prereg, and reported with Holm-adjusted p-values over all listed ablations or without significance language. The site's results explorer is labelled "test-day sensitivity, not used for selection".
- **Test ledger.** `results/test_ledger.jsonl` gets a line every time a test day is simulated, including re-runs after bug fixes. The README reports the count of `simulate` uses; tuning runs (`validation` lines) are counted apart.
- **Enforcement** (`cpp/apps/day_guard.hpp`, `python/mmml/ml/splits.py`). The symbol and date come from the `.evt` header, never the file name.
  - **Unguarded runs:** the dev days of BTCUSDT and ETHUSDT (2024-12-01, 2025-01-01, 2025-02-01, 2025-03-01), and the generated demo market (exactly symbol `SYNTHETIC`, date 20000101), which is neither a dev day nor a test day. Any other symbol or date is a test day.
  - **Relabelled files:** on every run, each loaded event's `local_ts` must lie on the header's UTC date, with 5 s of margin on both sides for messages received around midnight.
  - **A test day in `mmsim`** needs `--prereg FILE --selection FILE` and is refused (exit code 5, with the name of the wrong field) unless all of this holds:
    - the whole day is run (`minutes` = 0);
    - the git tree is clean (the ledger itself may be modified) and `mmsim.exe` lies in the main checkout, not in a linked worktree, which would have its own ledger;
    - every config field except the tuned ones, the run name, the arm and `fill_matched.target_fills` equals `primary_config`, or the ablation named with `--ablation NAME`. Missing and unknown fields are refused too. One exception was added after the freeze: a `primary_config` without `fill_matched.max_extra_bps`, when the widths are in bp, stands for the default of 100 given in §6;
    - the tuned fields (`as.gamma`, `as.requote_ticks`, `as.extra_half_spread_ticks`, or their bp forms, `as.alpha`, `as.beta`) equal the fold's selection file;
    - the grids are valid (below), and the selected values of every strategy in the selection file are a point of its grid;
    - with `--sig`, the file is version 2 and its horizon, model ID and model hash equal the selection's;
    - the ledger rules below hold.
  - `fill_matched` requires `alpha = beta = 0` on every day. On a test day its `target_fills` must equal the fills in the ledger's latest `result` line of the day's AS+ML run with the same ablation and selection file and with passed checks.
  - **Validation stage** (`mmsim --stage validation --prereg FILE`, no `--selection`): tunes on a test day that is the validation day of a later fold. All conditions above hold except those on the selection file, and in addition:
    - the tuned fields are a point of the prereg's grid for the strategy (`as_ml` with `--sig`, else `as`), and the arm is `as`;
    - the prereg has a later test day for the symbol;
    - the ledger holds a `result` line with passed checks of the day's test run for both primary strategies (`as` and `as_ml`, ablation `primary`), and for the run's own ablation and strategy. A day can therefore not be tuned on before it is tested. A started but unfinished run is not enough, and no `--rerun-reason` overrides this;
    - the line is logged with `stage` = `validation`. The model hash is logged but not checked, because no selection names the model yet.
    - Once a day has `validation` lines, its own selection files can no longer change, and an ablation's selection that was not used on the day before cannot appear, whatever the reason. Ablations with their own selection must therefore run on a day before anything is tuned on it.
    - Dev days are tuned on without this stage, and it is refused there. `TestLedger.check` applies the same ledger rule in Python.
  - **Dev ledger** (`results/dev_ledger.jsonl`): `walkforward` runs whose folds all evaluate dev days use it by default. It accepts only dev days, and its `prereg_sha256` is always null, also once a pre-registration exists: development is not bound by it. Such a run cannot write to the test ledger, a run on test days cannot write to the dev ledger, and one run cannot mix both. `mmsim` does not log dev days.
  - **Signal runs** (`walkforward`) on test days are refused unless all of this holds:
    - the ledger is the official one, in the main checkout, and the git tree is clean. Only generated symbols (`SYN...`, files whose `featdump_version` starts with `synthetic`) may use another ledger;
    - model, horizon, features, objective, hyperparameters, seed and all other training settings equal the prereg's `model`, or the ablation named with `--ablation`. The hyperparameters are read from the prereg, not tuned again;
    - the feature days are exactly the dev days plus the prereg's `test_days`;
    - `exp_id` is `sig-` plus 16 hex digits of the SHA-256 of that model configuration. A name cannot be chosen, so it cannot hide a repeat.
  - **The model must belong to the fold.** An AS+ML run on a test day, in either stage, needs a `signal` line in the ledger with the run's prereg hash, symbol and model hash, a `variant` whose model configuration equals that of the run's variant, and `day` = the test day; for `--stage validation`, `day` = the next registered test day. Without this rule a selection for `d_5` could name fold 6's model, which was stopped early on `d_5`, or an ablation's model could run as the primary. Python applies it when it wraps `.sig` files (`mmml.ml.sigio`) and when it scores a run; other callers use `TestLedger.require_signal`.
  - **Test-day prediction metrics are withheld.** `walkforward` writes the `.sig` files and neither prints nor stores IC, R², hit rate or validation loss of a test day, also when it is a later fold's validation day, until the ledger holds `result` lines with passed checks of both primary strategies on that day, and for an ablation's model also of that ablation with strategy `as_ml`. `walkforward --score RUN_DIR` then computes them from the stored `.sig` files.
  - `execsmoke` refuses every test day. The browser build loads only the symbol `SYNTHETIC`.
- **Pre-registration file** (`configs/prereg.json`, schema `mmsim-prereg-1`):

| Key | Value |
|---|---|
| `schema`, `frozen` | `"mmsim-prereg-1"`, `true` |
| `test_days` | `{symbol: [YYYYMMDD, ...]}` |
| `primary_config` | The complete `mmsim` config (see `configs/as_default.json`) without `name`, `arm`, the five tuned fields (in either unit) and `fill_matched.target_fills` |
| `grids` | `{"as": [point, ...], "as_ml": [point, ...]}`. A point holds exactly the five tuned fields, in one unit throughout. Both lists have the same number of distinct points and at least two widths; `as` has `alpha = beta = 0`; every `as_ml` point with `alpha = beta = 0` is in `as`. Checked by `check_grids` (C++) and `check_grid_parity` (`python/mmml/prereg.py`) on a shared fixture |
| `horizon_us` | Label horizon of the primary model |
| `model` | Complete configuration of the primary model, exactly these keys: `model`, `objective`, `features` (list), `hparams` (fixed, chosen on dev days), `seed`, `num_threads`, `max_rounds`, `early_stopping_rounds`, `label_scale`, `huber_delta_sd`, `winsor_q`, `train_stride`, `control`, `pool` |
| `claim` | `{"rule": "both", "bootstrap_ci_level": 0.95, "bootstrap_resamples": 10000, "bootstrap_seed": N, "wilcoxon_max_p": p, "ablations": "holm"}` with 0 < p ≤ 0.05 and a non-negative integer N, fixed before the first test run |
| `sim_seeds` | List of simulation seeds: first the `seed` of `primary_config` (the headline), then those of the seed ablations |
| `dev_days` | `{"YYYYMMDD": text}`: what each of the four dev days was used for |
| `dev_trials` | Every development trial: `[{"run_id", "kind", "purpose", "symbols", "days", "n_runs", "runs", "results", "failures"}, ...]`. `python -m mmml.dev_trials` generates this and `dev_days` from `results/dev_runs/`, the dev ledger and `configs/dev_trial_notes.json`; `--extra-root DIR` adds run directories from other checkouts, and runs listed as `required` in the notes must be found. `--check PREREG` reports a difference. A trial without a purpose is an error |
| `model_latency_us`, `order_notional`, `q_max_units` | Must equal the values in `primary_config` |
| `k_method`, `primary_metric` | Text |
| `ablations` | `{name: {"config": patch, "selection": name, "horizon_us": N, "model": patch}}`; every key is optional. `model` replaces keys of the primary `model`. All variants that share a selection must have the same model and horizon, so another model needs its own `selection`. `config` is a JSON merge patch on `primary_config` and may not set a tuned field. `selection` (default `"primary"`) names the selection the ablation uses. With its own `selection` it may have its own `grids` (same rules) |

- **Selection file** (one per symbol, fold and selection name; schema `mmsim-selection-1`), written after tuning on `d_{i−1}` and before the test day is run:

| Key | Value |
|---|---|
| `schema`, `frozen` | `"mmsim-selection-1"`, `true` |
| `selection` | `"primary"`, or the name an ablation refers to |
| `symbol`, `test_day`, `val_day` | `val_day` must be `d_{i−1}`: the newest dev or test day before `test_day` |
| `prereg_sha256` | Hash of the pre-registration it was made under |
| `strategies` | `{"as": {...}, "as_ml": {...}}`, each with exactly the five tuned fields, a point of the prereg's grids. Use the bp forms: the price of the test day is not known when the file is written. `as` has `alpha = beta = 0`. `mmsim` uses `as_ml` when `--sig` is given, else `as` (also for `flat` and `fill_matched`) |
| `signal` | `{"horizon_us", "model_id", "model_sha256"}` of the frozen model (`as_ml` only) |

- **Ledger format.** `<repository>/results/test_ledger.jsonl`, located from the executable or the package, never from the working directory. It is one JSON object per line and is shared by Python (`stage` = `signal`: predictions and IC on the test day) and `mmsim` (`stage` = `simulate` for test runs, `validation` for tuning runs, `result` for finished test runs).
  - Keys of every line: `exp_id`, `stage`, `symbol`, `day` (YYYYMMDD integer), `git_commit`, `prereg_sha256`, `run_id`, `rerun_reason` (text or null), `timestamp_utc` (ISO 8601), `n_previous` (earlier uses of the same key).
  - `signal` adds `model_sha256` and `variant` (`"primary"` or the ablation it was trained for; null on dev days). `simulate` and `validation` add `sim_index`, `purpose`, `extra_half_spread_ticks`, `extra_half_spread_bps` (one of the two is null), `arm`, `strategy`, `ablation`, `selection`, `selection_sha256`, `model_sha256`, `sig_sha256`, `config_sha256` and `config`.
  - `result` adds `arm`, `strategy`, `ablation`, `selection`, `selection_sha256`, `model_sha256`, `fills` and `checks_ok`. `mmsim` appends it after a test run has finished and its files are written. It is not a use.
  - `mmsim` sets `exp_id` to `sim-` plus 16 hex digits of `config_sha256`, the hash of the settings (arm, strategy, fixed and tuned fields, model). The run name, the fill target and the spelling of numbers do not enter it.
  - **One use:** (`exp_id`, `stage`, `symbol`, `day`) may appear once. A repeat needs `--rerun-reason TEXT`, which is logged. So does a run whose selection file differs from the one used earlier for the same day and selection name.
  - A line is appended **before** every `run_day`, so aborted runs count. The steps of one `fill_matched` search share a `run_id` and have `sim_index` 0, 1, 2, ...; only `sim_index` 0 (or a line without that key) counts as a use.
  - Every line must carry the same `prereg_sha256`. A different one is refused whatever the reason.
  - Check and append happen under an exclusive lock file (`test_ledger.jsonl.lock`) that both languages use. If the line cannot be written, the run is refused.
  - Both test suites read `cpp/tests/fixtures/test_ledger.jsonl` (made-up values) and check their own lines against its keys.
- `backtest-auditor` must review any change to features, labels, splits, fills or metrics.

## 8. Metrics and statistics

- **PnL:** net of fees, mark-to-mid equity sampled every 1 minute of local time. Returns are 1-min equity changes in USDT, which is scale-free for Sharpe.
- **Sharpe:** `mean / std · √525600` (365-day annualization) over the concatenated 1-min PnL changes of all test days. A Lo (2002) autocorrelation-adjusted figure and the per-day Sharpe are reported next to it.
- **Tuning objective (A1-B6).** Validation-day selection maximises **mean net PnL per minute subject to a minimum fill count**, not Sharpe, because a strategy with negative edge "improves" its Sharpe by trading less. Every arm reports a PnL decomposition: spread capture, adverse selection (1 s), fees, inventory PnL and the end-of-day exit cost. Two controls are always reported: a **flat** (no trading) arm and a **fill-matched** AS arm whose spread is widened until its fill count matches the ML arm's within `fill_matched.tolerance` (default 1%, at least 1 fill). `summary.json` reports `matched`, the status and the achieved count. If unwidened AS already has ≤ target fills, or the search is capped, non-monotone or out of iterations without a match, the arm is flagged and `mmsim` exits with code 4; such a run is not a valid control. The claim states plainly if X and Y are negative.
- **Sample size (A1-S8).** Test days are `d_5 … d_12`: 8 per symbol, 16 symbol-days. BTC and ETH on the same date are not independent, so a pooled bootstrap resamples calendar days jointly for both symbols. Notional order size is fixed, so price level does not weight days (A1-N6).
- **Also reported:** total net PnL, PnL per day, fill count, maker fill ratio, average spread captured, inventory stats (mean |q|, time at limit), max drawdown, and adverse selection (mid move 1 s after fill).
- **Bootstrap** (seed and resample count registered in the prereg's `claim`): a stationary block bootstrap (Politis–Romano 1994), 10,000 resamples, with mean block length from the Politis–White (2004) automatic selector. Blocks never span two days.
  - CI for each strategy's Sharpe (percentile and BCa).
  - **Paired** CI for ΔSharpe, using the same resampled indices for both strategies. The primary ΔSharpe interval is a **studentized** block bootstrap (Ledoit & Wolf 2008) on the paired minute series, with the block length chosen by Politis–White on the ΔPnL series and then frozen.
  - **Mandatory day-level check:** a Wilcoxon signed-rank test and a day-cluster bootstrap on the daily ΔPnL values. The BCa jackknife uses blocks or days, never single minutes.

## 9. Reproducibility

- Every run writes `results/runs/<timestamp>_<name>/` containing:
  - the config JSON;
  - the git commit hash;
  - the engine version;
  - the input file hashes: a full-file hash of every `.evt`/`.sig`/feature file, plus the converter's git hash (A1-S11). Python uses BLAKE2b, cached by size and modification time in `data/hashes.json`; `mmsim` uses SHA-256, cached next to the `.evt`;
  - the outputs.
- README and site numbers are filled **only** from such a run directory, and the run ID is cited next to the number.
- Seeds are fixed. Run `bench` on AC power with other heavy apps closed, and report the CPU model (AMD Ryzen AI 9 HX 370) and the compiler (MSVC 14.52 `/O2`).

## 10. Front end (`site/`)

**A — static site (main deliverable).** Built with React + TS + Vite and deployed to GitHub Pages via Actions; `base = /MarketMakingSimulator/`.

- **Results:** headline Sharpe with CI bars, ΔSharpe CI, cumulative PnL per test day, inventory histogram, ablation table, and the bench numbers.
- **Published market data is synthetic.** The Tardis terms (clause 9.2, sample data included) forbid passing on recorded data, reformatted data included, and clause 9.5(b) forbids publishing a model trained on it or access to one. The site therefore ships no recorded order book, trade or `.sig` data. The demo (C) and the replay theater run on the synthetic market of `python/mmml/synth_market.py`, and say so. Charts and statistics of the study are allowed (clause 9.3). The site build fails if its market data is not the synthetic one (`site/scripts/check-demo.mjs`).
- **Replay theater** (on the synthetic market, never on recorded days):
  - a canvas order-book heatmap (price × time, intensity = size);
  - our bid/ask quotes as lines and fills as markers;
  - an inventory and PnL strip;
  - play, pause, scrub and speed controls;
  - an AS ↔ AS+ML toggle on the same clip.
  - Clips are 2–5 min, recorded by `mmsim --record`.
- **Results explorer (M10, needs the tuned strategy and real runs):** sliders pick from a precomputed grid of real runs (entry latency × γ × maker fee × α) and show the resulting Sharpe and PnL. Rules, which also apply to every other published result:
  - charts and statistics come from logged runs only, and every chart cites its run ID;
  - any published time series is aggregated to 10 minutes or longer, with points at least 10 minutes apart;
  - no event-level data, fills, quotes or model files are published.
- **Methodology:** the assumptions from §5 and §7, the limitations, and the data caveat.

**Data contract:** `python/mmml/export_site.py` writes `site/public/data/`:

- `results.json`: parameter grids, AS vs AS+ML comparisons, ablations and bench numbers, each with a run ID, and a `stage` (development or test)
- `series/<study>_<symbol>.json`: cumulative PnL per setting and day, points at least 10 minutes apart
- `clips/<id>.json`, containing metadata plus base64 or `.bin` arrays

The schema is defined in `site/src/data/types.ts` and kept in sync with the exporter. The site build (`site/scripts/check-results.mjs`) refuses unknown fields, entries without a run ID, and any series finer than 10 minutes. Development studies are exported only with `--studies`; by default the site shows none of them.

**C — core (M11), the interactive demo.** An Emscripten build of the engine core (matching engine, execution sim and AS strategy) to `mmsim.wasm`, loaded by the site.
- It runs a bundled 16-minute synthetic market, plus a signal computed from its book by a stated imbalance formula (not a LightGBM output), entirely in the browser.
- The landing page has a compact version with five settings. The Simulator page adds a guided sequence and a lab with all eight: extra half-spread, maker fee, γ, latency, order size, inventory limit, cancel position in the queue, and α. The sim re-runs in about a second and the quotes, fills, inventory and PnL update.
- Every statement about what a setting does is checked by `npm --prefix site run test:sim`, which reruns the engine over the range of that setting.
- Settings are kept in the page address, and the page prints the `mmsim` command that gives the same fills.
- A live events/s counter shows the engine's speed on the visitor's own machine.
- It is labelled as a synthetic market whose results are not evidence of performance. The scientific result stays the precomputed walk-forward study (A).

**Two roles:**
- the **static site (A)** shows the most impressive, rigorously produced results;
- **WASM (C)** lets visitors see what their own parameters do.

## 11. Repo layout

```
SPEC.md CLAUDE.md .claude/PROMPT.md README.md docs/PROJECT.md docs/RESEARCH.md build.bat requirements.txt pyproject.toml
cpp/{include/mmsim,src,apps,tests}   external/{doctest,nlohmann}
python/mmml/{data,...}  python/tests   configs/   data/ (gitignored)   results/
site/   .claude/agents/   .vscode/tasks.json
```

## 12. Milestones

Commit and push to `origin/main` at the completion of each milestone. The front-end track (F1) runs in parallel with the engine milestones.

- [x] **F1 Site v1 (parallel track, starts now).** Build the static site from the approved mockup (canvas: https://claude.ai/artifact/VnYQLsDf38Hid7FCuvsVY8): landing, Replay theater (canvas renderer), Results, Methodology. It uses the typed data contract with mock data labelled "illustrative", synthetic replay clips, and a GitHub Pages workflow with a live URL. *Accept:*
  - the public URL loads;
  - Lighthouse performance ≥ 90 on desktop;
  - the replay runs at 60 fps;
  - every mock number is visibly labelled.

- [x] **M0 Scaffold.** Docs, agents, `build.bat`, venv, vendored headers, site scaffold. *Accept:* `.\build.bat all` passes; pytest passes; `npm --prefix site run build` passes.
- [x] **M1 Data.** `mmml.data.download` (resumable, retries, skip-if-present) and `mmml.data.convert` (pyarrow → `.evt`) for 24 symbol-days. *Accept:*
  - the converter unit tests pass;
  - tick and lot sizes are verified from the data;
  - a summary table lists events per file;
  - the total is ≥ 10M events, including at least one BTC and one ETH day.
- [x] **M2 Book + bench.** `event_reader`, `order_book`, `bench`. *Accept:*
  - doctest covers snapshot reset, level delete, depth queries, and recentering;
  - the book matches a naive `std::map` reference book at every batch end on a full day (randomized checks);
  - `bench` reports events/s over all files.
- [x] **M3 Matching engine.** `order_pool`, `id_map`, `matching_engine` (optimised) + v0 reference, `l3_synth`, `mebench`, vendored Google Benchmark, `asan` build target. *Accept:*
  - every edge-case test in §4.1 passes;
  - the randomized differential test passes over ≥ 10M random ops against v0;
  - the ASan test run is clean;
  - `mebench` reports orders/s and p50/p99/p99.9 per op for v0 vs optimised, on synthetic flow and on L3 flow derived from real data;
  - the numbers are summarised in PROJECT §9.
- [x] **M4 Execution sim.** `latency`, `exec_sim` (on the matching engine), `fees`, `portfolio`. *Accept:* unit tests for
  - queue depletion by trades and by each cancel-position model;
  - L2/phantom reconciliation (no double count after a trade);
  - trade-through;
  - partial fills;
  - order-arrival latency (an order can't fill before it arrives);
  - fee arithmetic;
  - inventory limits.
- [x] **M5 AS baseline.** `strategy_as`, `mmsim` with a JSON config, PnL series output. *Accept:*
  - runs on all days;
  - sanity checks: γ → 0 widens risk-neutrally, a larger γ reduces |q|, zero latency fills more;
  - results are written to the run dir.
  - *Outcome (2026-12-16):* runs on all eight development symbol-days; test days stay locked. Larger γ reduces |q|. Zero latency does not reliably fill more: BTC 28,953 fills against 28,944 at 5 ms, ETH 259,269 against 261,539.
- [x] **M6 Features.** `features`, `featdump`. *Accept:*
  - the no-lookahead perturbation test passes;
  - feature values match a slow Python reference on a 1-hour slice.
- [x] **M7 LightGBM + walk-forward.** `train.py`, `walkforward.py`, `.sig` writer, AS+ML in `mmsim`. *Accept:*
  - out-of-sample IC/R² is reported per fold;
  - each fold's test day is evaluated exactly once (asserted);
  - `backtest-auditor` review is passed.
  - *Outcome (2026-12-16):* run `20261216T135029Z_walkforward`, 16 folds, each test day run once. Rank correlation 0.34 to 0.48 in every fold.
- [x] **M8 Statistics + report.** `bootstrap.py` (tested against known cases, e.g. an i.i.d. normal Sharpe CI), `report.py`. *Accept:* the headline table with CIs and the ablations (h = 1 s / 5 s, OBI-only vs full features, linear regression vs LightGBM, spread-skew on/off, fee scenarios, latency sweep).
  - *Outcome (2026-12-16), with a smaller scope:* the headline table with intervals is in `results/summary/walkforward_report.md`. No ablations were registered for the test days, since no variant had passed in development; those comparisons exist on development days only (`results/summary/dev_*.md`).
- [x] **M9 Perf + README.** Profile and optimise the L2 book, the matching engine and the event loop. Fill the README with the benchmark table (events/s, orders/s, p50/p99 per op, before/after), the design decisions and the Sharpe results (with run IDs).
  - *Outcome (2026-12-16):* benchmarks are in `results/summary/benchmarks.md`, and the README gives the results with links to their runs.
- [x] **M10 Site with real results.** `export_site.py`, replay clips from `mmsim --record` on the synthetic market (§10), real Results, ablations and benchmark charts, Results explorer (precomputed grid, under the publication rules of §10), screenshots and a replay GIF in the README. *Accept:* the public URL loads, the numbers match `results/summary`, and clips play smoothly at 60 fps.
  - *Outcome (2026-12-16), with a smaller scope:* the site is live with the simulator, evidence and the two final results. The replay clips and the results explorer were dropped: visitors run the engine itself in the browser (M11), and there is no trading improvement to explore.
- [x] **M11 WASM interactive demo (core; starts as soon as M5 lands).** Emscripten build target for the core, a bundled synthetic market + imbalance signal (§10), a JS↔WASM API (run(config) → series), and the "Try it" section wired to live sliders. *Accept:*
  - the results match the native `mmsim` on the same slice and config, bit-exact or within a stated tolerance;
  - a re-run takes under about 2 s on a laptop;
  - the bundle is under about 15 MB compressed;
  - it is labelled illustrative.
