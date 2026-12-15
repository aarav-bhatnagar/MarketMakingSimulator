import { useRef, useState } from 'react'
import { CanvasTip } from '../components/FigureKit'
import type { Dataset, DatasetDay as DayStats } from '../data/types'
import { useElementWidth } from '../lib/canvas'
import { useTheme } from '../lib/theme'

// Feed latency (exchange to receipt) of every symbol-day: median to 99th percentile, from
// dataset.json. Drawn at the real pixel width, so its text keeps its size on phones.

const H = 250
const T = 14
const B = 46
const L = 34
const MAX = 15
const MON = 'JFMAMJJASOND'

function Panel({ sym, days, color }: { sym: string; days: DayStats[]; color: string }) {
  const box = useRef<HTMLDivElement>(null)
  const w = useElementWidth(box)
  const [hover, setHover] = useState<number | null>(null)
  const step = (w - L - 6) / days.length
  const x = (i: number) => L + step * (i + 0.5)
  const y = (ms: number) => T + (H - T - B) * (1 - ms / MAX)
  const d = hover === null ? null : days[hover]
  const label = `${sym}: median feed latency ${Math.min(...days.map((q) => q.feed_latency_p50_us / 1000)).toFixed(1)} to ${Math.max(...days.map((q) => q.feed_latency_p50_us / 1000)).toFixed(1)} ms per day. The values are in the table below.`
  return (
    <div className="lat-panel" ref={box}>
      <div className="lat-title">{sym}</div>
      {w > 0 && (
        <div className="fig-stage">
          <svg width={w} height={H} role="img" aria-label={label} onPointerLeave={() => setHover(null)}>
            {[0, 5, 10, 15].map((v) => (
              <g key={v}>
                <line x1={L} x2={w} y1={y(v)} y2={y(v)} stroke={v ? 'var(--grid)' : 'var(--axis)'} />
                <text x={L - 8} y={y(v) + 4} textAnchor="end">
                  {v}
                </text>
              </g>
            ))}
            {days.map((q, i) => {
              const a = q.feed_latency_p50_us / 1000
              const b = q.feed_latency_p99_us / 1000
              return (
                <g key={q.date} onPointerEnter={() => setHover(i)}>
                  <rect x={x(i) - step / 2} y={T} width={step} height={H - T} fill={hover === i ? 'var(--band)' : 'transparent'} />
                  <line x1={x(i)} x2={x(i)} y1={y(a)} y2={y(b)} stroke={color} strokeWidth="2" />
                  <circle cx={x(i)} cy={y(a)} r="5" fill={color} />
                  <circle cx={x(i)} cy={y(b)} r="4" fill="var(--paper)" stroke={color} strokeWidth="2" />
                  <text x={x(i)} y={H - B + 18} textAnchor="middle">
                    {MON[Number(q.date.slice(5, 7)) - 1]}
                  </text>
                  <text x={x(i)} y={H - B + 37} textAnchor="middle" className={q.snapshot_blocks > 1 ? 'lat-gap' : undefined}>
                    {q.snapshot_blocks - 1}
                  </text>
                </g>
              )
            })}
          </svg>
          <CanvasTip
            tip={
              d && {
                key: d.date,
                x: x(hover!),
                y: y(d.feed_latency_p99_us / 1000),
                title: d.date,
                lines: [
                  `median ${(d.feed_latency_p50_us / 1000).toFixed(1)} ms`,
                  `p99 ${(d.feed_latency_p99_us / 1000).toFixed(1)} ms`,
                  `${d.snapshot_blocks - 1} reconnects`,
                ],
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

export default function LatencyChart({ dataset }: { dataset: Dataset }) {
  useTheme()
  return (
    <div className="lat">
      <div className="fig-legend">
        <span><svg width="12" height="12"><circle cx="6" cy="6" r="5" fill="var(--ink-2)" /></svg>median, ms</span>
        <span><svg width="12" height="12"><circle cx="6" cy="6" r="4" fill="none" stroke="var(--ink-2)" strokeWidth="2" /></svg>99th percentile, ms</span>
        <span>Lower row: reconnects that day</span>
      </div>
      <div className="lat-grid">
        <Panel sym="BTCUSDT" days={dataset.days.filter((d) => d.symbol === 'BTCUSDT')} color="var(--bid)" />
        <Panel sym="ETHUSDT" days={dataset.days.filter((d) => d.symbol === 'ETHUSDT')} color="var(--ask)" />
      </div>
    </div>
  )
}
