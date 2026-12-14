import { useMemo, useState } from 'react'
import type { Dataset } from '../data/types'
import { FONT, line, polyPath, text, useCanvasFigure } from '../lib/canvas'
import { prefersReducedMotion } from '../lib/motion'

// Port of DataCity3D.dc.html: one 3-D bar per symbol-day, height = events per
// day, dark cap = trades on the same scale. Values come from
// public/data/dataset.json (generated from data/bin/*.stats.json), never from
// constants in this file. Canvas, continuous rotation (t = ms / 80).

const W = 1100
const H = 440
const TICK_MS = 80
const MON = ['J', 'F', 'M', 'A', 'M', 'J', 'J', 'A', 'S', 'O', 'N', 'D']
const MONL = ['Jan', 'Feb', 'Mar', 'Apr', 'May', 'Jun', 'Jul', 'Aug', 'Sep', 'Oct', 'Nov', 'Dec']
const SYMS = ['BTCUSDT', 'ETHUSDT'] as const
type Sym = (typeof SYMS)[number]
type Sel = 'both' | Sym
const HUE: Record<Sym, number> = { BTCUSDT: 216, ETHUSDT: 12 }
const ROWY: Record<Sym, number> = { BTCUSDT: 0.62, ETHUSDT: -0.62 }
const SYM_COLOR: Record<Sym, string> = { BTCUSDT: '#1F4E99', ETHUSDT: '#B4442C' }

interface Model {
  dates: string[]
  data: Record<Sym, ([number, number] | null)[]>
  total: number
  trades: number
  k: number
  pending: number
}

function buildModel(ds: Dataset): Model {
  const dates = [...new Set(ds.days.map((d) => d.date))].sort()
  const data = { BTCUSDT: [], ETHUSDT: [] } as Model['data']
  let total = 0
  let trades = 0
  let k = 0
  let pending = 0
  for (const sym of SYMS) {
    for (const date of dates) {
      const d = ds.days.find((x) => x.symbol === sym && x.date === date)
      if (d) {
        data[sym].push([d.n_events, d.n_trades])
        total += d.n_events
        trades += d.n_trades
        k++
      } else {
        data[sym].push(null)
        pending++
      }
    }
  }
  return { dates, data, total, trades, k, pending }
}

const ease = (u: number) => {
  const v = Math.max(0, Math.min(1, u))
  return 1 - Math.pow(1 - v, 3)
}

function draw(ctx: CanvasRenderingContext2D, m: Model, t: number, sel: Sel) {
  const n = m.dates.length
  const half = (n - 1) / 2
  const th = -0.32 + 0.055 * Math.sin(t * 0.012)
  const c = Math.cos(th)
  const s = Math.sin(th)
  const S = 74
  const TILT = 0.4
  const HPM = 1.0
  const CX = 556
  const CY = 312
  const P = (x: number, y: number, z: number): [number, number, number] => {
    const xr = x * c - y * s
    const yr = x * s + y * c
    return [CX + xr * S, CY + yr * S * TILT - z * HPM, yr]
  }
  const Wb = 0.31
  const LX = -0.55
  const LY = 0.55
  const lnorm = Math.hypot(LX, LY)
  const shade = (base: number, nx: number, ny: number) => base + 10 * ((nx * LX + ny * LY) / lnorm)
  const visible = (nx: number, ny: number) => nx * s + ny * c > 0

  // floor and back wall
  const FX = half + 0.65
  const FY = 1.12
  const fl = [P(-FX, -FY, 0), P(FX, -FY, 0), P(FX, FY, 0), P(-FX, FY, 0)]
  polyPath(ctx, fl.flatMap((p) => [p[0], p[1]]))
  ctx.fillStyle = '#F4F3EE'
  ctx.fill()
  ctx.strokeStyle = '#E3E2DC'
  ctx.lineWidth = 1
  ctx.stroke()
  for (const mv of [50, 100, 150, 200]) {
    const a = P(-FX, -FY, mv)
    const b = P(FX, -FY, mv)
    line(ctx, a[0], a[1], b[0], b[1], '#E3E2DC', 0.75)
    text(ctx, mv + 'M', a[0] - 8, a[1] + 4, { size: 11, fill: '#6B6E76', family: FONT.mono, anchor: 'end' })
  }
  const a0 = P(-FX, -FY, 0)
  const a1 = P(-FX, -FY, 225)
  line(ctx, a0[0], a0[1], a1[0], a1[1], '#6B6E76', 1)
  text(ctx, 'M EVENTS / DAY', a1[0] + 10, a1[1] - 8, { size: 11, fill: '#6B6E76', anchor: 'middle', ls: 0.06 })

  // bars, back to front
  interface Bar {
    sym: Sym
    x: number
    y: number
    d: [number, number] | null
    depth: number
    rise: number
  }
  const bars: Bar[] = []
  for (const sym of ['ETHUSDT', 'BTCUSDT'] as const) {
    m.data[sym].forEach((d, i) => {
      const x = i - half
      const y = ROWY[sym]
      const rise = d ? ease((t - i * 1.2 - (sym === 'ETHUSDT' ? 4 : 0)) / 18) : 1
      bars.push({ sym, x, y, d, depth: P(x, y, 0)[2], rise })
    })
  }
  bars.sort((a, b) => a.depth - b.depth)

  const sideDefs: { n: [number, number]; q: [[number, number], [number, number]] }[] = [
    { n: [1, 0], q: [[1, -1], [1, 1]] },
    { n: [-1, 0], q: [[-1, 1], [-1, -1]] },
    { n: [0, 1], q: [[1, 1], [-1, 1]] },
    { n: [0, -1], q: [[-1, -1], [1, -1]] },
  ]
  const face = (pts: [number, number, number][], fill: string, op: number) => {
    polyPath(ctx, pts.flatMap((p) => [p[0], p[1]]))
    ctx.globalAlpha = op
    ctx.fillStyle = fill
    ctx.fill()
    ctx.strokeStyle = '#FDFDFB'
    ctx.lineWidth = 0.6
    ctx.lineJoin = 'round'
    ctx.stroke()
    ctx.globalAlpha = 1
  }
  const box = (b: Bar, z0: number, z1: number, L: number, op: number, hue: number) => {
    for (const sd of sideDefs) {
      if (!visible(sd.n[0], sd.n[1])) continue
      const [qa, qb] = sd.q
      face(
        [
          P(b.x + qa[0] * Wb, b.y + qa[1] * Wb, z0),
          P(b.x + qb[0] * Wb, b.y + qb[1] * Wb, z0),
          P(b.x + qb[0] * Wb, b.y + qb[1] * Wb, z1),
          P(b.x + qa[0] * Wb, b.y + qa[1] * Wb, z1),
        ],
        `hsl(${hue},56%,${Math.round(shade(L - 10, sd.n[0], sd.n[1]))}%)`,
        op,
      )
    }
    face(
      [P(b.x - Wb, b.y - Wb, z1), P(b.x + Wb, b.y - Wb, z1), P(b.x + Wb, b.y + Wb, z1), P(b.x - Wb, b.y + Wb, z1)],
      `hsl(${hue},56%,${Math.round(L + 12)}%)`,
      op,
    )
  }
  const tags: { x: number; y: number; t: string; c: string }[] = []
  const GHOST = 40
  for (const b of bars) {
    const dim = sel !== 'both' && sel !== b.sym
    const op = dim ? 0.18 : 1
    if (!b.d) {
      const ring = (z: number) => [
        P(b.x - Wb, b.y - Wb, z),
        P(b.x + Wb, b.y - Wb, z),
        P(b.x + Wb, b.y + Wb, z),
        P(b.x - Wb, b.y + Wb, z),
      ]
      const r0 = ring(0)
      const r1 = ring(GHOST)
      ctx.setLineDash([3, 3])
      ctx.lineDashOffset = -((t * 0.5) % 6)
      ctx.strokeStyle = dim ? '#C9C7BF' : '#6B6E76'
      ctx.lineWidth = 1
      polyPath(ctx, r0.flatMap((p) => [p[0], p[1]]))
      ctx.stroke()
      polyPath(ctx, r1.flatMap((p) => [p[0], p[1]]))
      ctx.globalAlpha = 0.55
      ctx.fillStyle = '#FDFDFB'
      ctx.fill()
      ctx.globalAlpha = 1
      ctx.stroke()
      for (let j = 0; j < 4; j++) {
        ctx.beginPath()
        ctx.moveTo(r0[j][0], r0[j][1])
        ctx.lineTo(r1[j][0], r1[j][1])
        ctx.stroke()
      }
      ctx.setLineDash([])
      ctx.lineDashOffset = 0
      if (!dim) {
        const tp = P(b.x, b.y, GHOST)
        tags.push({ x: tp[0], y: tp[1] - 12, t: 'pending', c: '#4A4D55' })
      }
      continue
    }
    const ev = b.d[0] / 1e6
    const tr = b.d[1] / 1e6
    const h = ev * b.rise
    const capH = tr * b.rise
    const base = b.sym === 'BTCUSDT' ? 70 : 72
    box(b, 0, h - capH, base, op, HUE[b.sym])
    box(b, h - capH, h, base - 40, op, HUE[b.sym])
    if (sel === b.sym && b.rise > 0.98) {
      const tp = P(b.x, b.y, h)
      tags.push({ x: tp[0], y: tp[1] - 10, t: ev.toFixed(1), c: '#16181D' })
    }
  }
  for (const g of tags) text(ctx, g.t, g.x, g.y, { size: 11, fill: g.c, family: FONT.mono, anchor: 'middle' })

  let prevYear = ''
  m.dates.forEach((date, i) => {
    const q = P(i - half, FY + 0.12, 0)
    const mo = Number(date.slice(5, 7)) - 1
    const yr = date.slice(0, 4)
    text(ctx, MON[mo], q[0], q[1] + 16, { size: 12, fill: '#3D4048', family: FONT.mono, anchor: 'middle' })
    if (yr !== prevYear) text(ctx, yr, q[0], q[1] + 29, { size: 10, fill: '#6B6E76', family: FONT.mono, anchor: 'middle' })
    prevYear = yr
  })
  for (const sym of SYMS) {
    const q = P(FX + 0.15, ROWY[sym], 0)
    text(ctx, sym, q[0], q[1] + 4, { size: 12, fill: SYM_COLOR[sym], weight: 600, ls: 0.06 })
  }
}

export default function DataCity3D({ dataset }: { dataset: Dataset }) {
  const [sel, setSel] = useState<Sel>('both')
  // prefers-reduced-motion: start paused on a fully risen static frame; the
  // button still lets the reader start the motion explicitly.
  const [moving, setMoving] = useState(() => !prefersReducedMotion())
  const m = useMemo(() => buildModel(dataset), [dataset])
  const riseDone = 40 * TICK_MS
  const { canvasRef, timeRef, setTime } = useCanvasFigure({
    width: W,
    height: H,
    running: moving,
    initialTime: moving ? 0 : 40 * TICK_MS,
    draw: (ctx, ms) => draw(ctx, m, ms / TICK_MS, sel),
  })

  const totB = (m.total / 1e9).toFixed(2) + 'B'
  const listFor = (sym: Sym) =>
    m.data[sym]
      .map((d, i) => MONL[Number(m.dates[i].slice(5, 7)) - 1] + ' ' + (d ? (d[0] / 1e6).toFixed(1) + 'M' : 'pending'))
      .join(', ')
  const aria =
    'Three-dimensional bar chart of real dataset sizes, events per day in millions, one bar per symbol-day. Total ' +
    totB +
    ' events across ' +
    m.k +
    ' converted symbol-days. BTCUSDT: ' +
    listFor('BTCUSDT') +
    '. ETHUSDT: ' +
    listFor('ETHUSDT') +
    '.'
  const first = m.dates[0]
  const last = m.dates[m.dates.length - 1]
  const fmtMonth = (d: string) => MONL[Number(d.slice(5, 7)) - 1] + ' ' + d.slice(0, 4)

  const toggleMotion = () => {
    // Finish the rise-in before pausing so the bars never freeze half-grown.
    if (moving && timeRef.current < riseDone) setTime(riseDone)
    setMoving(!moving)
  }

  return (
    <div className="fig-city">
      <div className="fig-head">
        <div>
          <div className="fig-kicker">Dataset · Binance USDT-M perpetuals · 1st of each month</div>
          <div className="fig-city-total">
            <span className="mono">{totB}</span> events
          </div>
          <div className="fig-city-sub">
            across {m.k} symbol-days · <span className="mono">{((100 * m.trades) / m.total).toFixed(1)}%</span> are
            trades · {m.pending ? m.pending + ' still converting' : 'all ' + m.k + ' converted'}
          </div>
        </div>
        <div className="fig-legend">
          <span>
            <svg width="14" height="14" viewBox="0 0 14 14" aria-hidden="true">
              <rect x="1" y="1" width="12" height="12" fill="hsl(216,56%,62%)" />
            </svg>
            BTCUSDT
          </span>
          <span>
            <svg width="14" height="14" viewBox="0 0 14 14" aria-hidden="true">
              <rect x="1" y="1" width="12" height="12" fill="hsl(12,58%,66%)" />
            </svg>
            ETHUSDT
          </span>
          <span>
            <svg width="14" height="14" viewBox="0 0 14 14" aria-hidden="true">
              <rect x="1" y="1" width="12" height="4" fill="#163A73" />
              <rect x="1" y="5" width="12" height="8" fill="hsl(216,56%,80%)" />
            </svg>
            dark cap = trades (same scale)
          </span>
          {m.pending > 0 && (
            <span>
              <svg width="14" height="14" viewBox="0 0 14 14" aria-hidden="true">
                <rect x="1.5" y="1.5" width="11" height="11" fill="none" stroke="#6B6E76" strokeDasharray="2 2" />
              </svg>
              pending conversion
            </span>
          )}
        </div>
      </div>
      <div className="fig-scroll" tabIndex={0} role="region" aria-label="Figure 2 chart, scrolls horizontally">
        <canvas
          ref={canvasRef}
          className="fig-canvas"
          style={{ aspectRatio: `${W} / ${H}` }}
          role="img"
          aria-label={aria}
        />
      </div>
      <div className="fig-controls">
        <div role="group" aria-label="Highlight a symbol" className="btn-row">
          {(
            [
              ['both', 'Both symbols'],
              ['BTCUSDT', 'BTCUSDT'],
              ['ETHUSDT', 'ETHUSDT'],
            ] as const
          ).map(([key, label]) => (
            <button
              key={key}
              type="button"
              className="btn"
              aria-pressed={sel === key}
              onClick={() => setSel(key)}
            >
              {label}
            </button>
          ))}
          <button type="button" className="btn btn-ghost" aria-pressed={!moving} onClick={toggleMotion}>
            {moving ? 'Pause motion' : 'Resume motion'}
          </button>
        </div>
        <div className="fig-note">
          Real dataset sizes from the converter's stats files. Bar height = book updates + trades for the day; the dark
          cap is the trade count on the same scale.{' '}
          {m.pending
            ? 'Dashed outlines are days still converting; their height carries no data.'
            : `${fmtMonth(first)} to ${fmtMonth(last)}, the 1st of each month; values read from data/bin/*.stats.json.`}
        </div>
      </div>
    </div>
  )
}
