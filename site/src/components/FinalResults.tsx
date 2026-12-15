import type { ReactNode } from 'react'
import type { AblationRow, Comparison, Interval, Results, Stage } from '../data/types'
import { fmt, fmtDate } from '../lib/results'
import { niceTicks } from '../lib/scale'
import { Term } from './Glossary'
import { Pending, Table } from './Prose'

// The AS against AS+ML result. Everything renders from results.json; without data it says pending.

const span = (ivs: Interval[]) => niceTicks(Math.min(...ivs.map((i) => i.lo)), Math.max(...ivs.map((i) => i.hi)))
const pos = (v: number, ticks: number[]) => (100 * (v - ticks[0])) / (ticks[ticks.length - 1] - ticks[0])
const level = (i: Interval) => `${fmt(100 * i.level)}%`

function Axis({ ticks }: { ticks: number[] }) {
  const digits = ticks.some((t) => !Number.isInteger(t)) ? 1 : 0
  return (
    <div className="iv-row iv-axis" aria-hidden="true">
      <span />
      <span className="iv-track">
        {ticks.map((t) => (
          <i key={t} style={{ left: `${pos(t, ticks)}%` }}>
            {fmt(t, digits)}
          </i>
        ))}
      </span>
      <span />
    </div>
  )
}

function Row({ label, value, ticks, children }: { label: string; value: string; ticks: number[]; children: ReactNode }) {
  return (
    <div className="iv-row">
      <span>{label}</span>
      <span className="iv-track" aria-hidden="true">
        <i className="wf-zero" style={{ left: `${pos(0, ticks)}%` }} />
        {children}
      </span>
      <span className="iv-v">{value}</span>
    </div>
  )
}

function IntervalRow({ label, iv, ticks, color }: { label: string; iv: Interval; ticks: number[]; color: string }) {
  return (
    <Row label={label} value={`${fmt(iv.value, 2)} [${fmt(iv.lo, 2)}, ${fmt(iv.hi, 2)}]`} ticks={ticks}>
      <i className="iv-line" style={{ left: `${pos(iv.lo, ticks)}%`, width: `${pos(iv.hi, ticks) - pos(iv.lo, ticks)}%`, background: color }} />
      <i className="iv-dot" style={{ left: `${pos(iv.value, ticks)}%`, background: color }} />
    </Row>
  )
}

/** Sharpe of both arms and their paired difference, with intervals, per symbol and pooled. */
function SharpeIntervals({ items }: { items: Comparison[] }) {
  const a = span(items.flatMap((c) => [c.sharpe.as, c.sharpe.as_ml]))
  const d = span(items.map((c) => c.delta_sharpe))
  return (
    <div className="lat-grid">
      <div>
        <h3>Net Sharpe ratio, {level(items[0].sharpe.as)} interval</h3>
        {items.map((c) => (
          <div key={c.run_id + c.scope}>
            <IntervalRow label={`${c.scope}, AS`} iv={c.sharpe.as} ticks={a} color="var(--neutral-d)" />
            <IntervalRow label={`${c.scope}, AS + ML`} iv={c.sharpe.as_ml} ticks={a} color="var(--bid)" />
          </div>
        ))}
        <Axis ticks={a} />
      </div>
      <div>
        <h3>Paired difference, {level(items[0].delta_sharpe)} interval</h3>
        {items.map((c) => (
          <IntervalRow key={c.run_id + c.scope} label={c.scope} iv={c.delta_sharpe} ticks={d} color="var(--ink)" />
        ))}
        <Axis ticks={d} />
      </div>
    </div>
  )
}

/** AS+ML minus AS net PnL on every day. */
function DayDifferences({ items }: { items: Comparison[] }) {
  // A pooled comparison repeats the days of its symbols.
  const days = [...new Map(items.flatMap((c) => c.days).map((d) => [d.symbol + d.date, d])).values()]
  const diff = (d: Comparison['days'][number]) => d.as_ml.net - d.as.net
  const ticks = niceTicks(Math.min(...days.map(diff)), Math.max(...days.map(diff)))
  return (
    <div className="lat-grid">
      {[...new Set(days.map((d) => d.symbol))].map((s) => (
        <div key={s}>
          <h3>{s}, net PnL difference per day, USDT</h3>
          {days
            .filter((d) => d.symbol === s)
            .map((d) => {
              const v = diff(d)
              return (
                <Row key={d.date} label={fmtDate(d.date)} value={fmt(v, 1, true)} ticks={ticks}>
                  <i
                    className="wf-bar"
                    style={{
                      left: `${pos(Math.min(0, v), ticks)}%`,
                      width: `${Math.abs(pos(v, ticks) - pos(0, ticks))}%`,
                      background: v < 0 ? 'var(--ask)' : 'var(--bid)',
                    }}
                  />
                </Row>
              )
            })}
        </div>
      ))}
    </div>
  )
}

function AblationTable({ rows }: { rows: AblationRow[] }) {
  const ticks = span(rows.map((r) => r.delta_sharpe))
  return (
    <div>
      <h3>Sharpe difference under other assumptions, {level(rows[0].delta_sharpe)} interval</h3>
      {rows.map((r, i) => (
        <div key={r.group + r.label + r.scope}>
          {r.group !== rows[i - 1]?.group && <div className="iv-group">{r.group}</div>}
          <IntervalRow label={`${r.label}, ${r.scope}`} iv={r.delta_sharpe} ticks={ticks} color="var(--ink)" />
        </div>
      ))}
      <Axis ticks={ticks} />
    </div>
  )
}

const Runs = ({ stage, items }: { stage: Stage; items: { run_id: string }[] }) => (
  <p className="figure-caption">
    <span className="tag">{stage === 'test' ? 'Test days' : 'Development data'}</span>{' '}
    <span className="run-id">Run {[...new Set(items.map((x) => x.run_id))].join(', ')}.</span>
  </p>
)

/** Everything exported for one stage; `results` is null until the file has loaded. */
export function FinalResults({ results, stage }: { results: Results | null; stage: Stage }) {
  const comparisons = results?.comparisons.filter((c) => c.stage === stage) ?? []
  const ablations = results?.ablations.filter((a) => a.stage === stage) ?? []
  const bench = stage === 'test' ? (results?.bench ?? []) : []
  const controls = comparisons.flatMap((c) => c.controls.map((q) => [`${c.scope}, ${q.label}`, fmt(q.net, 1), fmt(q.fills)]))
  const pending: [ReactNode, ReactNode][] = []
  if (stage === 'test') {
    const p = <Pending>pending</Pending>
    if (!comparisons.length)
      pending.push(
        [<>Net <Term k="sharpe">Sharpe ratio</Term> on unseen days, AS → AS + LightGBM</>, <Pending key="p">[X] → [Y]</Pending>],
        ['Paired 95% interval on the Sharpe difference', <Pending key="p">[lo, hi]</Pending>],
        ['Net PnL difference on every test day', p],
      )
    if (!ablations.length) pending.push(['Ablations: latency, fees, cancel model, feature groups', p])
    if (!bench.length) pending.push(['Engine throughput and add-order latency against the reference', p])
  }
  return (
    <div className="final">
      {comparisons.length > 0 && (
        <>
          <SharpeIntervals items={comparisons} />
          <DayDifferences items={comparisons} />
          {controls.length > 0 && <Table title="Controls, per day" mono columns={['Arm', 'Net PnL, USDT', 'Fills']} rows={controls} />}
          <Runs stage={stage} items={comparisons} />
        </>
      )}
      {ablations.length > 0 && (
        <>
          <AblationTable rows={ablations} />
          <Runs stage={stage} items={ablations} />
        </>
      )}
      {bench.length > 0 && (
        <Table title="Engine" mono columns={['Measure', 'Value', 'Run']} rows={bench.map((b) => [b.label, `${fmt(b.value)} ${b.unit}`, b.run_id])} />
      )}
      {pending.length > 0 && <Table title="Pending results" columns={['Measure', 'Value']} rows={pending} />}
    </div>
  )
}
