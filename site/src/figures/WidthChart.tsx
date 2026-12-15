import { useRef, useState, type ReactNode } from 'react'
import { CanvasTip } from '../components/FigureKit'
import type { GridCell, GridStudy } from '../data/types'
import { useElementWidth } from '../lib/canvas'
import { eligible, fmt, mainCells, uniq, type Selection } from '../lib/results'
import { symlog } from '../lib/scale'

// Net PnL per day against quote width, one panel per symbol and one line per risk aversion.
// Filled points have enough fills on every day. The vertical scale is logarithmic beyond 100 USDT.

const H = 360
const T = 12
const B = 46
const L = 60
const R = 14
const LINEAR = 100
const TICKS = [100, 0, -100, -1000, -10000]
const TOP = symlog(200, LINEAR)
const BOTTOM = symlog(-24000, LINEAR)

interface Props {
  study: GridStudy
  sel: Selection
  onSelect: (s: Selection) => void
}

function Panel({ study, symbol, sel, onSelect }: Props & { symbol: string }) {
  const box = useRef<HTMLDivElement>(null)
  const w = useElementWidth(box)
  const [hover, setHover] = useState<number | null>(null)
  const cells = mainCells(study).filter((c) => c.symbol === symbol)
  const widths = uniq(cells.map((c) => c.width_bps))
  const others = uniq(cells.map((c) => c.gamma_per_bp)).filter((g) => g !== sel.gamma)
  const step = (w - L - R) / widths.length
  const x = (bp: number) => L + step * (widths.indexOf(bp) + 0.5)
  const y = (v: number) => T + ((H - T - B) * (TOP - symlog(v, LINEAR))) / (TOP - BOTTOM)
  const line = (g: number) => cells.filter((c) => c.gamma_per_bp === g).sort((a, b) => a.width_bps - b.width_bps)
  const points = (cs: GridCell[]) => cs.map((c) => `${x(c.width_bps)},${y(c.mean.net)}`).join(' ')
  const worst = (c: GridCell) => Math.min(...c.days.map((d) => d.net))
  const best = (c: GridCell) => Math.max(...c.days.map((d) => d.net))
  const dot = (c: GridCell, r: number, color: string) => {
    const ok = eligible(c, study.fill_floor)
    return (
      <circle
        key={c.cell}
        cx={x(c.width_bps)}
        cy={y(c.mean.net)}
        r={ok ? r : r - 0.75}
        fill={ok ? color : 'var(--paper)'}
        stroke={ok ? 'var(--paper)' : color}
        strokeWidth="1.5"
      />
    )
  }
  const main = line(sel.gamma)
  const at = main.find((c) => c.width_bps === hover)
  return (
    <div className="lat-panel" ref={box}>
      <div className="lat-title">{symbol}</div>
      {w > 0 && (
        <div className="fig-stage">
          <svg
            width={w}
            height={H}
            role="img"
            aria-label={`${symbol}: net PnL per day against extra half-spread at risk aversion ${sel.gamma}. ${main.map((c) => `${c.width_bps} bp: ${fmt(c.mean.net, 1)}`).join('; ')}.`}
            onPointerLeave={() => setHover(null)}
          >
            {widths.map((bp) => (
              <rect
                key={bp}
                className="wc-hit"
                x={x(bp) - step / 2}
                y={T}
                width={step}
                height={H - T - 24}
                fill={sel.symbol === symbol && sel.width === bp ? 'var(--grid)' : hover === bp ? 'var(--band)' : 'transparent'}
                onPointerEnter={() => setHover(bp)}
                onClick={() => onSelect({ ...sel, symbol, width: bp })}
              />
            ))}
            <g pointerEvents="none">
              {TICKS.map((v) => (
                <g key={v}>
                  <line x1={L} x2={w - R} y1={y(v)} y2={y(v)} stroke={v ? 'var(--grid)' : 'var(--ink)'} />
                  <text x={L - 8} y={y(v) + 4} textAnchor="end">
                    {fmt(v, 0, true)}
                  </text>
                </g>
              ))}
              {widths.map((bp) => (
                <text key={bp} x={x(bp)} y={H - B + 16} textAnchor="middle">
                  {bp}
                </text>
              ))}
              <text x={L + (w - L - R) / 2} y={H - 6} textAnchor="middle" className="lat-axis">
                Extra half-spread, bp
              </text>
              {others.map((g) => (
                <g key={g}>
                  <polyline points={points(line(g))} fill="none" stroke="var(--neutral-l)" strokeWidth="1.25" />
                  {line(g).map((c) => dot(c, 4, 'var(--neutral)'))}
                </g>
              ))}
              {main.map((c) => (
                <line
                  key={c.cell}
                  x1={x(c.width_bps)}
                  x2={x(c.width_bps)}
                  y1={y(best(c))}
                  y2={y(worst(c))}
                  stroke="var(--bid)"
                  strokeWidth="6"
                  opacity="0.25"
                />
              ))}
              <polyline points={points(main)} fill="none" stroke="var(--bid)" strokeWidth="2" strokeLinejoin="round" />
              {main.map((c) => dot(c, 6.5, 'var(--bid)'))}
            </g>
          </svg>
          <CanvasTip
            tip={
              at
                ? {
                    key: at.cell,
                    x: x(at.width_bps),
                    y: y(at.mean.net),
                    title: `${at.width_bps} bp, γ ${at.gamma_per_bp}`,
                    lines: [
                      `net ${fmt(at.mean.net, 1, true)} USDT/day`,
                      `days ${fmt(worst(at), 0, true)} to ${fmt(best(at), 0, true)}`,
                      `fewest fills ${fmt(at.min_fills)}`,
                    ],
                  }
                : null
            }
            width={w}
            height={H}
          />
        </div>
      )}
    </div>
  )
}

const Key = ({ children }: { children: ReactNode }) => (
  <svg width="16" height="14" aria-hidden="true">
    {children}
  </svg>
)

export function WidthChart(p: Props) {
  return (
    <div className="lat">
      <div className="fig-legend">
        <span>
          <Key>
            <circle cx="8" cy="7" r="6" fill="var(--bid)" />
          </Key>
          At least {p.study.fill_floor} fills on every day
        </span>
        <span>
          <Key>
            <circle cx="8" cy="7" r="5" fill="none" stroke="var(--bid)" strokeWidth="1.5" />
          </Key>
          Fewer: too few to judge
        </span>
        <span>
          <Key>
            <rect x="5" width="6" height="14" fill="var(--bid)" opacity="0.25" />
          </Key>
          Worst to best day
        </span>
        <span>
          <Key>
            <line x2="16" y1="7" y2="7" stroke="var(--neutral)" strokeWidth="1.5" />
          </Key>
          Other risk aversions
        </span>
      </div>
      <div className="lat-grid">
        {p.study.symbols.map((s) => (
          <Panel key={s} {...p} symbol={s} />
        ))}
      </div>
    </div>
  )
}
