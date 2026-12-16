// The eight settings a visitor can change: what each one is, its range, what raising it does,
// and how it appears in a shared link and in the native command. The sentences in `effect` are
// results of the engine on the synthetic market. scripts/test-sim.mjs runs every value of every
// grid and checks each sentence, so a changed sentence needs a changed check.
import { CANCEL_MODELS, type SimParams } from './types.ts'

export type Settings = Omit<SimParams, 'warmup_min'>
export type ParamKey = keyof Settings

/** configs/as_default.json; the test compares them. */
export const DEFAULTS: Settings = {
  extra_half_spread_bps: 0,
  maker_bps: 2,
  gamma: 1e-3,
  latency_us: 5000,
  order_notional: 1000,
  q_max_units: 5,
  cancel_model: CANCEL_MODELS.uniform,
  alpha: 0,
}

const MINUS = '−'
const int = (v: number) => v.toLocaleString('en-US')

export interface ParamInfo {
  key: ParamKey
  name: string
  sym?: string
  unit: string
  /** Values of the slider, in order. */
  grid: number[]
  show: (v: number) => string
  /** One line under the slider of the overview. */
  short: string
  what: string
  /** What raising it did on the synthetic market, other settings at their defaults. */
  effect: string
  tradeoff: string
  /** Key and value in a shared link. */
  url: string
  toUrl?: (v: number) => string
  fromUrl?: (s: string) => number
}

const CANCEL_NAMES = ['uniform', 'back', 'front'] // index = mmsim::CancelModel

export const PARAMS: ParamInfo[] = [
  {
    key: 'extra_half_spread_bps',
    name: 'Extra quote width',
    sym: 'w',
    unit: 'basis points (bp, 0.01% of the price), added on each side',
    grid: [0, 0.1, 0.2, 0.3, 0.4, 0.5, 0.6, 0.8, 1, 1.5, 2, 3],
    show: (v) => (v ? `+${v} bp` : '0 bp'),
    short: 'How much further from the price we quote.',
    what: 'The quoting model picks a distance from the price, about 0.24 bp here. This setting moves both quotes further out.',
    effect: 'Fewer fills at every step: 568 at 0, 75 at 0.5 bp, none at 3 bp. Each unit traded earns more up to 1 bp (past that, three fills or fewer are left), yet the total earned from the spread falls after 0.1 bp.',
    tradeoff: 'More per trade against fewer trades. A loss that shrinks because trading stops is not an edge.',
    url: 'width',
  },
  {
    key: 'maker_bps',
    name: 'Maker fee',
    unit: 'bp of the value of each fill; negative means a rebate',
    grid: [-1, -0.5, 0, 0.5, 1, 1.5, 2, 2.5, 3, 4],
    show: (v) => `${v < 0 ? MINUS : ''}${Math.abs(v).toFixed(1)} bp`,
    short: 'What the exchange takes from every fill.',
    what: 'The charge for a fill of a waiting order. The default is the base rate of Binance futures. The closing trade always pays the taker fee of 5 bp.',
    effect: 'The fills do not change at all, because this quoter ignores its fee. The cost rises in exact proportion.',
    tradeoff: 'Not a choice but a condition: it sets how much a quote must earn.',
    url: 'fee',
  },
  {
    key: 'gamma',
    name: 'Risk aversion',
    sym: 'γ',
    unit: '1 / (tick × order size)',
    grid: [1e-4, 2e-4, 5e-4, 1e-3, 2e-3, 5e-3, 1e-2, 2e-2, 5e-2, 0.1],
    show: (v) => String(v),
    short: 'How hard the quotes push a position back to zero.',
    what: 'With a position open, both quotes shift to make the trade that reduces it more likely. The model also quotes wider when γ is high.',
    effect: 'The average position falls at every step, from 2.7 orders to 0.2. Fills rise at first, up to γ = 0.002, then fall to 18 at 0.1.',
    tradeoff: 'Less exposure to price moves against worse prices for getting out and, at high values, little trading.',
    url: 'gamma',
  },
  {
    key: 'latency_us',
    name: 'Latency',
    unit: 'milliseconds, for orders and for cancels',
    grid: [0, 1000, 2000, 5000, 10000, 20000, 50000, 100000, 200000, 500000],
    show: (v) => `${v / 1000} ms`,
    short: 'The delay before the exchange sees our order.',
    what: 'The time from our decision to its arrival at the exchange. Until a cancel arrives, the old quote can still be hit.',
    effect: 'No steady trend up to 100 ms: 561 to 614 fills. Beyond that, more quotes are refused on arrival (93 at 5 ms, 393 at 500 ms) and fills drop to 445.',
    tradeoff: 'Speed costs money in practice. Here the quoter decides only every 100 ms, so shorter delays change little.',
    url: 'latency',
    toUrl: (v) => String(v / 1000),
    fromUrl: (s) => Number(s) * 1000,
  },
  {
    key: 'order_notional',
    name: 'Order size',
    unit: 'value of one order, in the currency of the synthetic market',
    grid: [250, 500, 1000, 2000, 5000, 10000],
    show: int,
    short: 'The value of each order.',
    what: 'The value of each quote, capped at 5% of the usual size waiting at the best price.',
    effect: 'The result per unit traded stays the same within 2%, so gains and losses scale with size. The cap binds at 10,000.',
    tradeoff: 'Size multiplies a result; it does not improve one. Larger real orders would also move the market, which is not modelled.',
    url: 'size',
  },
  {
    key: 'q_max_units',
    name: 'Inventory limit',
    sym: 'q max',
    unit: 'orders, long or short',
    grid: [1, 2, 3, 4, 5, 6, 8, 10],
    show: (v) => `${v} ${v === 1 ? 'order' : 'orders'}`,
    short: 'The largest position allowed.',
    what: 'A hard stop. At the limit, the quote that would add to the position is withdrawn.',
    effect: 'More fills and a larger peak position up to 8 orders. Above 8 the fills stay the same, because the position never reaches 7 orders.',
    tradeoff: 'A tight limit caps the risk but leaves only one side quoting for part of the time.',
    url: 'limit',
  },
  {
    key: 'cancel_model',
    name: 'Cancels in the queue',
    unit: 'assumption: back, uniform or front',
    grid: [CANCEL_MODELS.back, CANCEL_MODELS.uniform, CANCEL_MODELS.front],
    show: (v) => ['Uniform', 'Back', 'Front'][v],
    short: 'Where in the queue others give up.',
    what: 'The data shows that size left a queue, not which orders left. If they were ahead of us (front), we move up; if behind (back), we do not.',
    effect: 'From back to uniform to front, fills rise from 557 to 568 to 613.',
    tradeoff: 'Not a choice but an unknown. A conclusion should hold under all three.',
    url: 'cancels',
    toUrl: (v) => CANCEL_NAMES[v],
    fromUrl: (s) => CANCEL_NAMES.indexOf(s),
  },
  {
    key: 'alpha',
    name: 'Signal weight',
    sym: 'α',
    unit: 'none; 0 ignores the forecast, 1 takes it at face value',
    grid: [0, 0.2, 0.4, 0.6, 0.8, 1, 1.2, 1.4, 1.6, 1.8, 2, 3],
    show: (v) => v.toFixed(1),
    short: 'How far a price forecast shifts the quotes.',
    what: 'A forecast from the sizes waiting to buy and to sell moves both quotes up or down. The synthetic market is built so that this forecast has some value.',
    effect: 'Quotes are replaced more often at every step, 2,091 to 7,534. The loss on inventory halves by α = 3, but fills and fees rise: the net result is best at α = 1.',
    tradeoff: 'Better-placed quotes against lost places in the queue, since every new quote starts at the back.',
    url: 'signal',
  },
]
export const PARAM = Object.fromEntries(PARAMS.map((p) => [p.key, p])) as Record<ParamKey, ParamInfo>

export const PRESETS: { name: string; note: string; set: Partial<Settings> }[] = [
  { name: 'Default', note: 'The engine’s default settings.', set: {} },
  { name: 'No fees', note: 'Shows what the quotes earn by themselves.', set: { maker_bps: 0 } },
  { name: 'Wide quotes', note: 'Trades rarely, earns more each time.', set: { extra_half_spread_bps: 0.5 } },
  { name: 'Cautious', note: 'Holds little: high risk aversion, limit of 2 orders.', set: { gamma: 2e-2, q_max_units: 2 } },
  { name: 'Slow trader', note: 'Every order arrives half a second late.', set: { latency_us: 500000 } },
  { name: 'With forecast', note: 'The forecast at face value.', set: { alpha: 1 } },
]

export const same = (a: Settings, b: Settings) => PARAMS.every((p) => a[p.key] === b[p.key])
const changed = (s: Settings) => PARAMS.filter((p) => s[p.key] !== DEFAULTS[p.key])

/** "?width=0.3&fee=0", or '' at the defaults. */
export function toQuery(s: Settings): string {
  const q = changed(s).map((p) => `${p.url}=${p.toUrl ? p.toUrl(s[p.key]) : s[p.key]}`)
  return q.length ? `?${q.join('&')}` : ''
}

/** Settings from a link. Unknown keys and values that are not on a slider are ignored. */
export function fromQuery(query: string): Settings {
  const q = new URLSearchParams(query)
  const s = { ...DEFAULTS }
  for (const p of PARAMS) {
    const raw = q.get(p.url)
    if (!raw) continue
    const v = p.fromUrl ? p.fromUrl(raw) : Number(raw)
    if (p.grid.includes(v)) s[p.key] = v
  }
  return s
}

/** The same market and run with the native program, for the Windows command prompt. The test runs it. */
export function nativeCommand(s: Settings, warmup_min: number): string[] {
  const set: Record<ParamKey, (v: number) => string[]> = {
    // the config file gives the width in ticks, so that form is removed first
    extra_half_spread_bps: (v) => ['/as/extra_half_spread_ticks=null', '/fill_matched/max_extra_ticks=null', `/as/extra_half_spread_bps=${v}`],
    maker_bps: (v) => [`/exec/maker_bps=${v}`],
    gamma: (v) => [`/as/gamma=${v}`],
    latency_us: (v) => [`/exec/entry_latency_us=${v}`, `/exec/cancel_latency_us=${v}`],
    order_notional: (v) => [`/as/order_notional=${v}`],
    q_max_units: (v) => [`/as/q_max_units=${v}`],
    cancel_model: (v) => [`/exec/cancel_model=${CANCEL_NAMES[v]}`],
    alpha: (v) => [`/as/alpha=${v}`],
  }
  const args = [`/warmup_min=${warmup_min}`, ...changed(s).flatMap((p) => set[p.key](s[p.key]))].map((a) => `--set ${a}`)
  if (s.alpha !== 0) args.push('--sig data\\demo\\demo.sig')
  return [
    'set PYTHONPATH=python',
    '.venv\\Scripts\\python -m mmml.synth_market --out data\\demo --evt data\\demo\\demo.evt',
    `bin\\release\\mmsim.exe configs\\as_default.json data\\demo\\demo.evt --name lab ${args.join(' ')}`,
  ]
}
