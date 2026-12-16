import { useRef, useState } from 'react'
import { useElementWidth } from '../lib/canvas'
import { niceTicks } from '../lib/scale'
import { C, useTheme } from '../lib/theme'
import { num } from '../sim/explain'
import { TRACE, TRACE_COLS, type SimResult } from '../sim/types'

const H = 350
const TOP = 14
const BOTTOM = 34
const LEFT = 52

/** One series over the whole run, with the run before it behind. */
export function LineCompare({ now, prev, label, get, digits }: {
  now: SimResult
  prev: SimResult | null
  label: string
  /** Value at row i of the trace. */
  get: (r: SimResult, i: number) => number
  digits: number
}) {
  useTheme()
  const box = useRef<HTMLDivElement>(null)
  const w = useElementWidth(box)
  const [hover, setHover] = useState<number | null>(null)
  const rows = now.trace.length / TRACE_COLS
  const n = Math.min(400, rows)
  const row = (k: number) => Math.round((k * (rows - 1)) / (n - 1))
  const series = (r: SimResult) => Array.from({ length: n }, (_, k) => get(r, row(k)))
  const a = series(now)
  const b = prev && prev.trace.length === now.trace.length ? series(prev) : null
  const ticks = niceTicks(Math.min(...a, ...(b ?? [])), Math.max(...a, ...(b ?? [])), 4)
  const [t0, t1] = [ticks[0], ticks[ticks.length - 1]]
  const x = (k: number) => LEFT + (k * (w - LEFT - 8)) / (n - 1)
  const y = (v: number) => TOP + (H - TOP - BOTTOM) * (1 - (v - t0) / (t1 - t0))
  const path = (s: number[]) => s.map((v, k) => `${k ? 'L' : 'M'}${x(k).toFixed(1)} ${y(v).toFixed(1)}`).join('')
  const minutes = (now.trace[(rows - 1) * TRACE_COLS + TRACE.ts_us] - now.trace[TRACE.ts_us]) / 6e7
  const k = hover
  return (
    <div ref={box} className="range-chart">
      <div className="rc-head">
        <b>{label}</b>
        <span className="mono">
          {k !== null && `${((k * minutes) / (n - 1)).toFixed(1)} min: ${num(a[k], digits)}${b ? `, before ${num(b[k], digits)}` : ''}`}
        </span>
      </div>
      {w > 0 && (
        <svg
          width={w}
          height={H}
          role="img"
          aria-label={`${label}: ends at ${num(a[n - 1], digits)}${b ? `, before ${num(b[n - 1], digits)}` : ''}; ranges from ${num(Math.min(...a), digits)} to ${num(Math.max(...a), digits)}.`}
          onPointerMove={(e) => {
            const r = e.currentTarget.getBoundingClientRect()
            setHover(Math.max(0, Math.min(n - 1, Math.round(((e.clientX - r.left - LEFT) / (w - LEFT - 8)) * (n - 1)))))
          }}
          onPointerLeave={() => setHover(null)}
        >
          {ticks.map((t) => (
            <g key={t}>
              <line x1={LEFT} x2={w} y1={y(t)} y2={y(t)} stroke={t === 0 ? C.axis : C.grid} />
              <text x={LEFT - 8} y={y(t) + 4} textAnchor="end">{num(t, t1 - t0 < 4 ? 1 : 0)}</text>
            </g>
          ))}
          {[0, 2, 4, 6, 8, 10].map((m) => (
            <text key={m} x={x((m / minutes) * (n - 1))} y={H - 12} textAnchor={m ? 'middle' : 'start'}>{m === 10 ? '10 min' : m}</text>
          ))}
          {b && <path d={path(b)} fill="none" stroke={C.neutral} strokeWidth="1.5" />}
          <path d={path(a)} fill="none" stroke={C.ask} strokeWidth="2" strokeLinejoin="round" />
          {k !== null && <line x1={x(k)} x2={x(k)} y1={TOP} y2={H - BOTTOM} stroke={C.muted} />}
        </svg>
      )}
      <div className="fig-legend">
        <span><i className="sim-key" style={{ background: 'var(--ask)' }} />this run</span>
        {b && <span><i className="sim-key" style={{ background: 'var(--neutral)' }} />before</span>}
      </div>
    </div>
  )
}
