// Site data contract (SPEC §10). Files under site/public/data/ are produced by
//   - site/scripts/build-dataset.mjs      -> dataset.json   (real, from data/bin/*.stats.json)
//   - python/mmml/export_site.py (M10)    -> results.json, series/<study>_<symbol>.json
//   - clips/<id>.json + .bin (replay theater, synthetic market only): not exported yet
// Keep these types and the generators in sync. Bump the matching *_SCHEMA_VERSION
// whenever a field changes meaning, is renamed or removed; readers check it.

// ---------------------------------------------------------------- dataset.json
export const DATASET_SCHEMA_VERSION = 1

/** One converted symbol-day, copied from `<SYM>_<YYYYMMDD>.stats.json`. */
export interface DatasetDay {
  symbol: string // e.g. "BTCUSDT"
  date: string // ISO date, "2024-12-01"
  n_events: number // n_book + n_trades
  n_book: number // incremental L2 book rows (including snapshot rows)
  n_trades: number
  feed_latency_p50_us: number // exchange -> receipt latency, sampled, microseconds
  feed_latency_p99_us: number
  snapshot_blocks: number // number of full-book snapshot runs (feed reconnects + 1)
  n_level_deletes: number // book rows with size 0 (a price level removed)
  tick_size: number
  lot_size: number
}

export interface Dataset {
  schema_version: number
  source: string
  generated_by: string
  totals: { symbol_days: number; n_events: number; n_book: number; n_trades: number; n_level_deletes: number }
  days: DatasetDay[]
}

// ---------------------------------------------------------------- results.json
// The site build checks these files field by field (scripts/check-results.mjs) and refuses
// unknown fields, so a change here needs the same change there and in export_site.py.
export const RESULTS_SCHEMA_VERSION = 2

/** Days that may be used for tuning, or days evaluated once with frozen settings. */
export type Stage = 'development' | 'test'

/** A point estimate with a two-sided bootstrap interval. */
export interface Interval {
  value: number
  lo: number
  hi: number
  level: number // e.g. 0.95
}

/** Means per day in USDT. net = spread_capture + inventory - maker_fees - eod_exit. */
export interface DayMeans {
  net: number
  spread_capture: number
  inventory: number
  maker_fees: number
  eod_exit: number // cost of closing the position at the end of the day
  fills: number
}

/** One setting on one symbol. */
export interface GridCell {
  symbol: string
  cell: string // key into SeriesFile.cum_pnl
  width_bps: number // added to each half-spread
  gamma_per_bp: number // risk aversion, per bp and per order unit
  requote_bps: number // 0 = one tick
  max_age_s: number
  days: { date: string; net: number; fills: number }[]
  mean: DayMeans
  min_fills: number // fewest fills on any day
}

export interface GridStudy {
  id: string
  run_id: string
  stage: Stage
  git_commit: string
  git_dirty: boolean
  runs: number
  symbols: string[]
  dates: string[]
  maker_bps: number
  taker_bps: number
  latency_ms: number
  fill_floor: number // fills needed on every day for a setting to be eligible
  cells: GridCell[]
  series: Record<string, string> // symbol -> path under data/
}

/** Cumulative net PnL in USDT. Points are at least 10 minutes apart (publication rule). */
export interface SeriesFile {
  schema_version: number
  run_id: string
  stage: Stage
  symbol: string
  days: { date: string; t_min: number[] }[] // minutes since scoring started
  cum_pnl: Record<string, number[][]> // cell -> day -> one value per t_min
}

export type StrategyId = 'as' | 'as_ml'

/** AS against AS+ML on the same days: the headline result once stage is 'test'. */
export interface Comparison {
  run_id: string
  stage: Stage
  scope: string // a symbol, or "Pooled"
  sharpe: Record<StrategyId, Interval> // annualised net Sharpe of one-minute PnL
  delta_sharpe: Interval // paired, as_ml - as
  controls: { label: string; net: number; fills: number }[] // flat and fill-matched arms, per day
  days: ({ date: string; symbol: string } & Record<StrategyId, { net: number; fills: number }>)[]
}

/** The AS+ML minus AS Sharpe difference under one changed assumption. */
export interface AblationRow {
  run_id: string
  stage: Stage
  group: string // e.g. "Order latency", "Cancel model"
  label: string // e.g. "20 ms"
  scope: string
  delta_sharpe: Interval
}

export interface BenchResult {
  run_id: string
  label: string
  value: number
  unit: string
}

export interface Results {
  schema_version: number
  generated_by: string
  studies: GridStudy[]
  comparisons: Comparison[]
  ablations: AblationRow[]
  bench: BenchResult[]
}

// ---------------------------------------------------------------- clips/<id>.json + <id>.bin
export const CLIP_SCHEMA_VERSION = 1

export type ClipDType = 'f32' | 'f64' | 'i32' | 'u32' | 'i64' | 'u8'

/** Location of one typed array inside the clip's .bin (little-endian). */
export interface ClipArray {
  dtype: ClipDType
  offset: number // bytes from the start of the .bin; aligned to the dtype size
  length: number // number of elements
}

export interface ClipMeta {
  schema_version: number
  id: string
  run_id: string
  symbol: string
  date: string
  t0_us: number // local timestamp of the first frame
  duration_s: number
  illustrative: boolean // synthetic clips are labelled as such
  strategies: StrategyId[]
  tick_size: number
  price_ticks: { lo: number; hi: number } // heatmap rows
  bin: string // file name of the companion .bin, relative to the json
  arrays: {
    frame_t_us: ClipArray // time of each heatmap column
    depth: ClipArray // n_frames * n_price_rows, resting size per (frame, price row)
    quotes: Record<StrategyId, { bid: ClipArray; ask: ClipArray }> // ticks, NaN = not quoting
    fills: Record<StrategyId, { t_us: ClipArray; px: ClipArray; side: ClipArray }>
    inventory: Record<StrategyId, ClipArray>
    pnl: Record<StrategyId, ClipArray>
  }
}
