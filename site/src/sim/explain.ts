// Turns the accounting of a run into sentences. Every number comes from the run itself.
import type { SimSummary } from './types.ts'

/** What a run is summarised by: the engine's summary and three sums over its fills and trace. */
export interface Outcome {
  summary: SimSummary
  /** Value bought and sold by our quotes, without the closing trade. */
  traded: number
  /** Time average of the absolute position, in orders. */
  avg_position: number
}

export type PartKey = 'spread' | 'inventory' | 'fees' | 'closing'
/** The four parts of the result, as signed contributions; they add up to the net result. */
export const PARTS: { key: PartKey; name: string; get: (s: SimSummary) => number }[] = [
  { key: 'spread', name: 'Spread earned', get: (s) => s.spread_capture },
  { key: 'inventory', name: 'Inventory', get: (s) => s.inventory_pnl },
  { key: 'fees', name: 'Fees', get: (s) => -s.maker_fees },
  { key: 'closing', name: 'Closing cost', get: (s) => -(s.eod_walk_cost + s.eod_taker_fee) },
]

export function num(v: number, d: number, plus = false): string {
  const s = Math.abs(v).toLocaleString('en-US', { minimumFractionDigits: d, maximumFractionDigits: d })
  const zero = Number(s.replaceAll(',', '')) === 0
  return (zero ? '' : v < 0 ? '−' : plus ? '+' : '') + s
}

/** Basis points of the value traded. */
export const perUnit = (o: Outcome, v: number) => (o.traded > 0 ? (v / o.traded) * 1e4 : 0)
/** The fee at which the same fills would give a zero result. Exact, because the quoter ignores its fee. */
export const breakEvenFee = (o: Outcome) => perUnit(o, o.summary.pnl_net + o.summary.maker_fees)

const COST: Record<PartKey, string> = {
  spread: 'fills on the wrong side of the price',
  inventory: 'price moves against the position',
  fees: 'fees',
  closing: 'closing the last position',
}
const GAIN: Record<PartKey, string> = { spread: 'the spread', inventory: 'price moves on the position', fees: 'fee rebates', closing: 'the closing trade' }

export interface Reading {
  head: string
  lines: string[]
  next: string
}

export function explain(o: Outcome): Reading {
  const s = o.summary
  if (s.fills === 0)
    return {
      head: 'No trade, so no profit and no loss.',
      lines: ['The market never reached our quotes.'],
      next: 'Quote closer to the price: reduce the extra width or the risk aversion.',
    }
  const parts = PARTS.map((p) => ({ key: p.key, v: p.get(s) })).sort((a, b) => a.v - b.v)
  const worst = parts[0]
  const best = parts[parts.length - 1]
  const made = s.pnl_net >= 0
  const cost = `${COST[worst.key]} cost ${num(-worst.v, 1)}`
  const gain = `${GAIN[best.key]} brought in ${num(best.v, 1)}`
  const cap = (t: string) => t[0].toUpperCase() + t.slice(1)
  const lines = [
    worst.v < 0 && best.v > 0 ? (made ? `${cap(gain)}; ${cost}.` : `${cap(cost)}; ${gain}.`) : `${cap(worst.v < 0 ? cost : gain)}.`,
  ]
  const edge = perUnit(o, s.spread_capture)
  const move = -perUnit(o, s.adverse_1s)
  if (move > 0)
    lines.push(
      `Our fills earned ${num(edge, 2)} bp at the moment of the trade, and one second later the price had moved ${num(move, 2)} bp against them${move > edge ? ', so they lost before any fee' : ''}.`,
    )
  else lines.push(`Our fills earned ${num(edge, 2)} bp at the moment of the trade, and the price then moved ${num(-move, 2)} bp in their favour within a second.`)
  const be = breakEvenFee(o)
  const rate = `${num(Math.abs(be), 2)} bp`
  lines.push(be < 0 ? `The same fills would break even only if the exchange paid us ${rate} on each.` : `The same fills break even at a fee of ${rate}.`)
  if (s.fills < 30) lines.push(`With only ${s.fills} ${s.fills === 1 ? 'fill' : 'fills'}, chance decides the result.`)
  const next = made
    ? 'Check the profit against other settings. A gain on one path of one synthetic market is not evidence.'
    : worst.key === 'fees'
      ? 'Set the fee to 0 to see what remains, or add quote width so that fewer trades pay it.'
      : worst.key === 'inventory'
        ? 'Raise the risk aversion, or lower the inventory limit, to hold less.'
        : 'Lower the inventory limit, so that less is left to close.'
  return { head: `${made ? 'Made' : 'Lost'} ${num(Math.abs(s.pnl_net), 1)}, from ${num(s.fills, 0)} ${s.fills === 1 ? 'fill' : 'fills'}.`, lines, next }
}

const MORE: Record<PartKey, (v: number) => string> = {
  spread: (v) => `the spread brought in ${num(Math.abs(v), 1)} ${v > 0 ? 'more' : 'less'}`,
  inventory: (v) => `price moves cost ${num(Math.abs(v), 1)} ${v > 0 ? 'less' : 'more'}`,
  fees: (v) => `fees cost ${num(Math.abs(v), 1)} ${v > 0 ? 'less' : 'more'}`,
  closing: (v) => `closing cost ${num(Math.abs(v), 1)} ${v > 0 ? 'less' : 'more'}`,
}

/** One sentence on what changed between two runs: the net result, the part that moved it most, and the fills. */
export function compare(now: Outcome, prev: Outcome): string {
  const d = now.summary.pnl_net - prev.summary.pnl_net
  const n = now.summary.fills - prev.summary.fills
  const fills = n === 0 ? 'the same number of fills' : `${num(Math.abs(n), 0)} ${n < 0 ? 'fewer' : 'more'} ${Math.abs(n) === 1 ? 'fill' : 'fills'}`
  if (Math.abs(d) < 0.05) return `The same result as before, with ${fills}.`
  const part = PARTS.map((p) => ({ key: p.key, v: p.get(now.summary) - p.get(prev.summary) })).sort((a, b) => (b.v - a.v) * d)[0]
  return `${num(Math.abs(d), 1)} ${d > 0 ? 'better' : 'worse'} than before: ${MORE[part.key](part.v)}, with ${fills}.`
}
