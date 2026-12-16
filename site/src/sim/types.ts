// Types of the browser simulator (M11). DemoManifest mirrors python/mmml/synth_market.py
// (bump MANIFEST_VERSION in both places together). Parameter and column names mirror
// kNames in cpp/wasm/mmsim_wasm.cpp; the engine checks them against the module at load.

export const MANIFEST_VERSION = 2

export interface DemoManifest {
  version: number
  /** Recorded market data may not be published; the build and the page refuse anything else. */
  source: 'synthetic'
  generator: string
  seed: number
  symbol: string
  date: number // YYYYMMDD, a placeholder
  tick_size: number
  lot_size: number
  minutes: number
  warmup_min: number
  n_events: number
  n_trades: number
  events_sha256: string
  files: Record<'slice.bin.gz' | 'signal.bin.gz', { bytes: number; sha256: string }>
  /** Forecast in ticks = coef_ticks x (bid size - ask size) / (bid size + ask size), best `levels` levels. */
  signal: { kind: 'book imbalance'; levels: number; coef_ticks: number; n_records: number }
}

/** mmsim::CancelModel */
export const CANCEL_MODELS = { uniform: 0, back: 1, front: 2 } as const

export interface SimParams {
  /** Risk aversion, 1 / (tick x order size). */
  gamma: number
  /** Entry and cancel latency. */
  latency_us: number
  maker_bps: number
  /** Quote currency per order, before the cap at 5% of the median touch size. */
  order_notional: number
  /** Inventory limit in multiples of the order size. */
  q_max_units: number
  cancel_model: number
  /** Signal weight; 0 is plain Avellaneda-Stoikov. */
  alpha: number
  warmup_min: number
  /** Distance added to the model's quote on each side, in basis points of the price. */
  extra_half_spread_bps: number
}

export const SUMMARY_KEYS = [
  'started', 'start_ts_us', 'end_ts_us', 'pnl_net', 'spread_capture', 'inventory_pnl', 'maker_fees', 'eod_walk_cost',
  'eod_taker_fee', 'adverse_1s', 'fills', 'fill_qty_lots', 'max_abs_q_lots', 'order_size_lots', 'q_max_lots', 'k_fit',
  'k_used', 'k_fit_ok', 'var_at_start', 'median_touch_lots', 'mid_start_ticks', 'decisions', 'signal_decisions',
  'quotes_placed', 'rej_post_only', 'fees_total', 'final_position_lots', 'liq_shortfall_lots', 'gaps', 'ledger_ok',
  'engine_ok', 'qmax_ok',
] as const
export type SimSummary = Record<(typeof SUMMARY_KEYS)[number], number>

/** Column offsets of one fill row. */
export const FILL = {
  local_ts_us: 0, exch_ts_us: 1, order_id: 2, side: 3, px_ticks: 4, qty_lots: 5, fee: 6, source: 7, mid_ticks: 8,
  mid_after_ticks: 9, position_after_lots: 10,
} as const
export const FILL_COLS = 11
/** `source` of the fills that close the last position (mmsim::FillSource). */
export const LIQUIDATION = 4

/** Column offsets of one trace row (one per 100 ms decision). */
export const TRACE = { ts_us: 0, mid_ticks: 1, equity: 2, position_lots: 3, bid_ticks: 4, ask_ticks: 5 } as const
export const TRACE_COLS = 6

export interface SimResult {
  params: SimParams
  summary: SimSummary
  /** Value bought and sold by our quotes, without the closing trade. */
  traded: number
  /** Time average of the absolute position, in orders. */
  avg_position: number
  /** Row-major, FILL_COLS per row. */
  fills: Float64Array<ArrayBuffer>
  /** Row-major, TRACE_COLS per row; NaN bid or ask means no working quote. */
  trace: Float64Array<ArrayBuffer>
  /** Wall time of the engine call, measured on this machine. */
  wall_ms: number
}

/** `full` asks for the fills and the trace as well as the sums. */
export type ToWorker = { base: string; params: SimParams; full: boolean }
export type FromWorker =
  | { type: 'result'; result: SimResult }
  | { type: 'error'; message: string }
