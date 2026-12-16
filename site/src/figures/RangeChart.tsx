import { useRef, useState } from 'react'
import { useElementWidth } from '../lib/canvas'
import { niceTicks } from '../lib/scale'
import { C, useTheme } from '../lib/theme'
import { num, type Outcome } from '../sim/explain'
import { PARAM, type ParamKey } from '../sim/params'
import type { RangePoint } from '../sim/client'


const TOP = 26
const BOTTOM = 34
const LEFT = 52

/** One measure over every value of one setting, with the current value marked. */
export function RangeChart({ param, points, at, label, get, digits = 0, height: H = 250 }: {
  param: ParamKey
  points: RangePoint[]
  at: number
  label: string
  get: (o: Outcome) => number
  digits?: number
  height?: number
}) {
  useTheme()
  const box = useRef<HTMLDivElement>(null)
  const w = useElementWidth(box)
  const [hover, setHover] = useState<number | null>(null)
  const info = PARAM[param]
  const pts = points.map((p) => ({ value: p.value, v: p.outcome && get(p.outcome) }))
  const known = pts.flatMap((p) => (p.v === null ? [] : [p.v]))
  const ticks = niceTicks(Math.min(0, ...known), Math.max(0, ...known), 4)
  const [t0, t1] = [ticks[0], ticks[ticks.length - 1]]
  const y = (v: number) => TOP + (H - TOP - BOTTOM) * (1 - (v - t0) / (t1 - t0))
  const step = (w - LEFT - 30) / (pts.length - 1)
  const x = (i: number) => LEFT + 14 + i * step
  const cur = pts.findIndex((p) => p.value === at)
  const show = hover ?? cur
  const sel = pts[show]
  const every = step < 44 ? 2 : 1
  const tickText = (v: number) => info.show(v).replace(/ (bp|ms|orders?)$/, '').replace(/^\+/, '')
  return (
    <div ref={box} className="range-chart">
      <div className="rc-head">
        <b>{label}</b>
        <span className="mono">{sel && sel.v !== null ? `${info.show(sel.value)}: ${num(sel.v, digits)}` : ''}</span>
      </div>
      {w > 0 && (
        <svg
          width={w}
          height={H}
          aria-hidden="true"
          onPointerMove={(e) => {
            const r = e.currentTarget.getBoundingClientRect()
            setHover(Math.max(0, Math.min(pts.length - 1, Math.round((e.clientX - r.left - LEFT - 14) / step))))
          }}
          onPointerLeave={() => setHover(null)}
        >
          {ticks.map((t) => (
            <g key={t}>
              <line x1={LEFT} x2={w} y1={y(t)} y2={y(t)} stroke={t === 0 ? C.axis : C.grid} />
              <text x={LEFT - 8} y={y(t) + 4} textAnchor="end">{num(t, t1 - t0 < 4 ? 1 : 0)}</text>
            </g>
          ))}
          {param !== 'cancel_model' && (
            <polyline
              points={pts.flatMap((p, i) => (p.v === null ? [] : [`${x(i)},${y(p.v)}`])).join(' ')}
              fill="none"
              stroke={C.neutral}
              strokeWidth="2"
            />
          )}
          {pts.map((p, i) => (
            <g key={p.value}>
              {p.v !== null && (
                <circle cx={x(i)} cy={y(p.v)} r={i === cur ? 7 : i === hover ? 6 : 4} fill={i === cur ? C.ask : C.neutralD} stroke={C.paper} strokeWidth="2" />
              )}
              {(i % every === 0 || i === cur) && !(every > 1 && i !== cur && Math.abs(i - cur) === 1) && (
                <text x={x(i)} y={H - 12} textAnchor="middle" className={i === cur ? 'rc-now' : undefined}>{tickText(p.value)}</text>
              )}
            </g>
          ))}
        </svg>
      )}
      <table className="sr">
        <caption>{`${label} for each value of ${info.name.toLowerCase()}`}</caption>
        <tbody>
          {pts.map((p) => (
            <tr key={p.value}>
              <th scope="row">{info.show(p.value)}</th>
              <td>{p.v === null ? 'running' : num(p.v, digits)}</td>
            </tr>
          ))}
        </tbody>
      </table>
    </div>
  )
}
