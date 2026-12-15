import { useRef, useState } from 'react'
import { CanvasTip } from '../components/FigureKit'
import type { DayMeans, GridCell, GridStudy } from '../data/types'
import { useElementWidth } from '../lib/canvas'
import { eligible, fmt, fmtDate, useSeries } from '../lib/results'
import { niceTicks } from '../lib/scale'

// One setting: how the mean daily net PnL is made up, and each day's cumulative PnL.

/** Parts of net PnL, each bar starting where the previous one ended. */
function Breakdown({ m }: { m: DayMeans }) {
  const parts: [string, number][] = [
    ['Spread capture', m.spread_capture],
    ['Inventory', m.inventory],
    ['Maker fees', -m.maker_fees],
    ['Closing trade', -m.eod_exit],
  ]
  let at = 0
  const bars = parts.map(([k, v]) => {
    const from = at
    at += v
    return { k, v, a: Math.min(from, at), b: Math.max(from, at) }
  })
  bars.push({ k: 'Net', v: m.net, a: Math.min(0, m.net), b: Math.max(0, m.net) })
  const lo = Math.min(...bars.map((b) => b.a))
  const hi = Math.max(...bars.map((b) => b.b))
  const pct = (v: number) => (100 * (v - lo)) / (hi - lo || 1)
  const color = (k: string, v: number) => (k === 'Net' ? 'var(--ink)' : v < 0 ? 'var(--ask)' : 'var(--bid)')
  return (
    <dl className="wf">
      {bars.map((b) => (
        <div key={b.k} className={b.k === 'Net' ? 'wf-net' : undefined}>
          <dt>{b.k}</dt>
          <dd className="wf-track" aria-hidden="true">
            <i className="wf-zero" style={{ left: `${pct(0)}%` }} />
            <i className="wf-bar" style={{ left: `${pct(b.a)}%`, width: `${pct(b.b) - pct(b.a)}%`, background: color(b.k, b.v) }} />
          </dd>
          <dd className="wf-v">{fmt(b.v, 1, true)}</dd>
        </div>
      ))}
    </dl>
  )
}

const H = 170
const T = 8
const B = 22
const L = 52
const R = 8

interface DayProps {
  day: GridCell['days'][number]
  t: number[]
  v: number[]
  ticks: number[]
}

function DayPanel({ day, t, v, ticks }: DayProps) {
  const box = useRef<HTMLDivElement>(null)
  const w = useElementWidth(box)
  const [hover, setHover] = useState<number | null>(null)
  const last = t.length - 1
  const lo = ticks[0]
  const hi = ticks[ticks.length - 1]
  const x = (m: number) => L + ((w - L - R) * m) / t[last]
  const y = (p: number) => T + ((H - T - B) * (hi - p)) / (hi - lo)
  const nearest = (m: number) => t.reduce((best, q, k) => (Math.abs(q - m) < Math.abs(t[best] - m) ? k : best), 0)
  const digits = ticks.some((q) => !Number.isInteger(q)) ? 1 : 0
  const i = hover ?? last
  return (
    <div className="lat-panel" ref={box}>
      <div className="day-head">
        <b>{fmtDate(day.date)}</b>
        <span>
          {fmt(day.net, 1, true)} USDT, {fmt(day.fills)} fills
        </span>
      </div>
      {w > 0 && (
        <div className="fig-stage">
          <svg
            width={w}
            height={H}
            role="img"
            aria-label={`${fmtDate(day.date)}: cumulative net PnL ends at ${fmt(day.net, 1)} USDT, lowest ${fmt(Math.min(...v), 1)}, highest ${fmt(Math.max(...v), 1)}.`}
            onPointerLeave={() => setHover(null)}
            onPointerMove={(e) => {
              const px = e.clientX - e.currentTarget.getBoundingClientRect().left
              setHover(nearest(((px - L) / (w - L - R)) * t[last]))
            }}
          >
            <rect width={w} height={H} fill="transparent" />
            {ticks.map((q) => (
              <g key={q}>
                <line x1={L} x2={w} y1={y(q)} y2={y(q)} stroke={q ? 'var(--grid)' : 'var(--neutral)'} />
                <text x={L - 8} y={y(q) + 4} textAnchor="end">
                  {fmt(q, digits)}
                </text>
              </g>
            ))}
            {[0, 6, 12, 18].map((h) => (
              <text key={h} x={x(h * 60)} y={H - 4} textAnchor={h ? 'middle' : 'start'}>
                {h} h
              </text>
            ))}
            <polyline
              points={t.map((m, k) => `${x(m).toFixed(1)},${y(v[k]).toFixed(1)}`).join(' ')}
              fill="none"
              stroke="var(--bid)"
              strokeWidth="2"
              strokeLinejoin="round"
            />
            {hover !== null && <line x1={x(t[i])} x2={x(t[i])} y1={T} y2={H - B} stroke="var(--muted)" />}
            <circle cx={x(t[i])} cy={y(v[i])} r="4.5" fill="var(--bid)" stroke="var(--paper)" strokeWidth="2" />
          </svg>
          <CanvasTip
            tip={
              hover === null
                ? null
                : {
                    key: String(i),
                    x: x(t[i]),
                    y: y(v[i]),
                    title: `${fmt(v[i], 1, true)} USDT`,
                    lines: [`after ${Math.floor(t[i] / 60)} h ${String(t[i] % 60).padStart(2, '0')} min`],
                  }
            }
            width={w}
            height={H}
          />
        </div>
      )}
    </div>
  )
}

export function CellDetail({ study, cell }: { study: GridStudy; cell: GridCell }) {
  const file = useSeries(study.series[cell.symbol] ?? null)
  const series = file === 'error' ? null : file
  const curves = series?.cum_pnl[cell.cell]
  const all = curves?.flat() ?? []
  const ticks = niceTicks(Math.min(...all, 0), Math.max(...all, 0))
  return (
    <div className="cell">
      <div className="cell-sum" aria-live="polite">
        <div className="cell-k">Net PnL per day, USDT</div>
        <div className="cell-v">{fmt(cell.mean.net, 1, true)}</div>
        <p>
          {fmt(cell.mean.fills)} fills a day, {fmt(cell.min_fills)} on the quietest.
          {!eligible(cell, study.fill_floor) && <b> Below {study.fill_floor}: too few to judge.</b>}
        </p>
        <Breakdown m={cell.mean} />
      </div>
      <div className="lat cell-days">
        {series && curves ? (
          cell.days.map((d, k) => <DayPanel key={d.date} day={d} t={series.days[k].t_min} v={curves[k]} ticks={ticks} />)
        ) : (
          <div className="fig-placeholder" role={file ? 'alert' : undefined}>
            <span>{file ? 'Could not load the daily series.' : 'Loading figure…'}</span>
          </div>
        )}
      </div>
    </div>
  )
}
