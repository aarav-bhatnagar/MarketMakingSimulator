// Site data contract (SPEC §10). Files under site/public/data/ are produced by
//   - site/scripts/build-dataset.mjs      -> dataset.json   (real, from data/bin/*.stats.json)
//   - python/mmml/export_site.py (M10)    -> results.json, grid.json, clips/<id>.json + .bin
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

// ---------------------------------------------------------------- results.json (M8 / M10)
export const RESULTS_SCHEMA_VERSION = 1

/** A point estimate with a two-sided bootstrap interval. */
export interface Interval {
  value: number
  lo: number
  hi: number
  level: number // e.g. 0.95
}

export type StrategyId = 'as' | 'as_ml'

export interface SymbolResult {
  symbol: string
  sharpe: Record<StrategyId, Interval> // annualised net Sharpe of 1-minute PnL
  delta_sharpe: Interval // paired, as_ml - as
  test_days: string[]
  /** Cumulative net PnL per test day, USDT, one value per minute. */
  cum_pnl: Record<StrategyId, { date: string; minutes: number[] }[]>
  /** Inventory histogram, lots. */
  inventory_hist: Record<StrategyId, { edges: number[]; counts: number[] }>
}

export interface AblationRow {
  id: string
  label: string
  delta_sharpe: Interval
  note?: string
}

export interface BenchResult {
  metric: string // e.g. "l2_replay_events_per_s", "me_add_p99_ns"
  value: number
  unit: string
  run_id: string
  preliminary: boolean
}

export interface Results {
  schema_version: number
  run_id: string // every number on the page cites this
  git_hash: string
  generated_at: string
  illustrative: boolean // true for mock/synthetic exports; the UI labels them
  symbols: SymbolResult[]
  ablations: AblationRow[]
  bench: BenchResult[]
}

// ---------------------------------------------------------------- grid.json (parameter explorer)
export const GRID_SCHEMA_VERSION = 1

export interface GridAxes {
  latency_ms: number[]
  gamma: number[]
  maker_fee_bp: number[]
  alpha: number[]
}

export interface Grid {
  schema_version: number
  run_id: string
  axes: GridAxes
  /** Row-major over axes in the order above; sharpe[i] and pnl[i] share an index. */
  sharpe: number[]
  pnl: number[]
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
