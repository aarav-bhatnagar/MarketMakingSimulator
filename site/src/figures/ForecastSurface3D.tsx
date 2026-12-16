import { useLayoutEffect, useRef, useState } from 'react'
import { CanvasTip, ViewControls } from '../components/FigureKit'
import { pointInPoly, useOrbit, useTip, type Tip, type View } from '../lib/orbit'
import { FONT, line, text, useCanvasFigure } from '../lib/canvas'
import { prefersReducedMotion } from '../lib/motion'
import { C, tone, useTheme } from '../lib/theme'
import S from '../data/forecastSurface.json'

// Real data (scripts/forecast_surface.py): the average LightGBM forecast of the next second's mid move, and the
// average move that followed, by order-book imbalance and spread, over the eight test days of BTC and ETH.
// Drawn straight between the averages. Canvas; the view sways and the section steps in continuous time
// (t = ms / 90), and the change between the two surfaces eases over 20 ticks.

const W = 1100
const H = 520
/** Phone layout: the surface, then the inset and key below it. */
const STACK = [
  { x: 0, y: 0, w: 840, h: 520 },
  { x: 840, y: 0, w: 260, h: 420, maxScale: 1.6 },
]
const TICK_MS = 90
const NX = 36
const NY = 24
const CX = 428
const CY = 258
const RR = 262
const E = 0.38
const HH = 96
const FL = -1.0
/** One row per spread group, equally spaced on the axis. */
const ROWS = S.spreads.length
const DWELL = 34 // ticks the section stays at each spread
const X0 = S.obi[0]
const X1 = S.obi[S.obi.length - 1]

/** Average at imbalance x and (fractional) spread row r, linear between the measured cells. */
function at(g: number[][], x: number, r: number) {
  const u = Math.min(S.obi.length - 1.000001, Math.max(0, ((x - X0) / (X1 - X0)) * (S.obi.length - 1)))
  const i = Math.floor(u)
  const row = (k: number) => g[k][i] + (g[k][i + 1] - g[k][i]) * (u - i)
  const a = Math.min(ROWS - 1, Math.max(0, r))
  const k = Math.min(ROWS - 2, Math.floor(a))
  return row(k) + (row(k + 1) - row(k)) * (a - k)
}
const ticks = (r: number) => S.spreads[r] + (r === 0 ? ' tick' : ' ticks')

const LEVELS = [-0.8, -0.6, -0.4, -0.2, 0.2, 0.4, 0.6, 0.8]

interface GP {
  X: number
  Y: number
  d: number
  z: number
  X0: number
  Y0: number
}
const grid: GP[] = Array.from({ length: (NX + 1) * (NY + 1) }, () => ({ X: 0, Y: 0, d: 0, z: 0, X0: 0, Y0: 0 }))
const cellOrder = new Int32Array(NX * NY)
const cellDepth = new Float64Array(NX * NY)

const cellPts = new Float64Array(8)

function drawSurface(
  ctx: CanvasRenderingContext2D,
  t: number,
  mRaw: number,
  v: View,
  hover: { x: number; y: number } | null,
  offer: (t: Tip | null) => void,
  slicePin: number | null,
) {
  const RRv = RR * v.zoom
  const Ev = Math.max(0.12, E + v.pitch * 0.4)
  const HHv = HH * v.zoom * (1 - 0.3 * v.pitch)
  const m = mRaw * mRaw * (3 - 2 * mRaw)
  const a = -0.62 + 0.26 * Math.sin(t * 0.012) + v.yaw
  const ca = Math.cos(a)
  const sa = Math.sin(a)
  const f = (x: number, r: number) => (1 - m) * at(S.actual, x, r) + m * at(S.forecast, x, r)
  const sOf = (Y: number) => ((Y + 1) / 2) * (ROWS - 1)
  const yOf = (r: number) => -1 + (2 * r) / (ROWS - 1)
  const projX = (X: number, Y: number) => CX + (X * ca - Y * sa) * RRv
  const projY = (X: number, Y: number, z: number) => CY + (X * sa + Y * ca) * RRv * Ev - z * HHv
  const seg = (x1: number, y1: number, x2: number, y2: number) => {
    ctx.moveTo(x1, y1)
    ctx.lineTo(x2, y2)
  }
  const seg3 = (X1: number, Y1: number, z1: number, X2: number, Y2: number, z2: number) =>
    seg(projX(X1, Y1), projY(X1, Y1, z1), projX(X2, Y2), projY(X2, Y2, z2))

  ctx.fillStyle = C.paper
  ctx.fillRect(0, 0, W, H)

  for (let iy = 0; iy <= NY; iy++) {
    for (let ix = 0; ix <= NX; ix++) {
      const X = X0 + ((X1 - X0) * ix) / NX
      const Y = -1 + (2 * iy) / NY
      const z = f(X, sOf(Y))
      const p = grid[iy * (NX + 1) + ix]
      p.X = projX(X, Y)
      p.Y = projY(X, Y, z)
      p.d = X * sa + Y * ca
      p.z = z
      p.X0 = p.X
      p.Y0 = projY(X, Y, 0)
    }
  }

  // the section rests at each spread, then slides to the next and back
  const leg = (t / DWELL) % (2 * ROWS - 2)
  const step = Math.floor(leg) + Math.max(0, Math.min(1, ((leg % 1) - 0.7) / 0.3))
  const sliceS = slicePin ?? (step <= ROWS - 1 ? step : 2 * ROWS - 2 - step)
  const sliceR = Math.round(sliceS)
  const sliceY = yOf(sliceS)
  const sliceRow = Math.min(NY - 1, Math.max(0, Math.floor(((sliceY + 1) / 2) * NY)))

  // frame
  ctx.beginPath()
  for (const v of [-0.5, 0, 0.5]) seg3(v, -1, FL, v, 1, FL)
  for (const sv of [1, 2]) seg3(-1, yOf(sv), FL, 1, yOf(sv), FL)
  for (const v of [-0.5, 0.5, 1]) seg3(-1, -1, v, 1, -1, v)
  for (const v of [0, 1]) seg3(v, -1, FL, v, -1, 1)
  seg3(-1, -1, FL, 1, -1, FL)
  ctx.strokeStyle = C.rule
  ctx.lineWidth = 0.75
  ctx.stroke()
  ctx.beginPath()
  ctx.moveTo(projX(-1, -1), projY(-1, -1, FL))
  ctx.lineTo(projX(1, -1), projY(1, -1, FL))
  ctx.lineTo(projX(1, 1), projY(1, 1, FL))
  ctx.lineTo(projX(-1, 1), projY(-1, 1, FL))
  ctx.closePath()
  ctx.strokeStyle = C.axis
  ctx.lineWidth = 1
  ctx.stroke()

  const zbX = projX(-1, -1)
  const zbY = projY(-1, -1, FL)
  const ztY = projY(-1, -1, 1)
  line(ctx, zbX, ztY, zbX, zbY, C.muted, 0.75)
  const sgn = (v: number) => (v === 0 ? '0' : (v > 0 ? '+' : '−') + (Math.abs(v) === 1 ? '1' : '.5'))
  for (const v of [1, 0.5, 0, -0.5]) {
    const qy = projY(-1, -1, v)
    line(ctx, zbX - 5, qy, zbX, qy, C.muted, 0.75)
    text(ctx, sgn(v), zbX - 9, qy + 4, { size: 12, fill: C.ink3, family: FONT.mono, anchor: 'end' })
  }

  // cells, back to front
  for (let iy = 0; iy < NY; iy++)
    for (let ix = 0; ix < NX; ix++) {
      const c = iy * NX + ix
      const i1 = iy * (NX + 1) + ix
      const i4 = i1 + NX + 1
      cellDepth[c] = (grid[i1].d + grid[i1 + 1].d + grid[i4 + 1].d + grid[i4].d) / 4
      cellOrder[c] = c
    }
  cellOrder.sort((u, v) => cellDepth[u] - cellDepth[v])

  const Lx = -0.45
  const Ly = 0.55
  const Lz = 0.7
  const Ln = Math.hypot(Lx, Ly, Lz)
  const dxw = (X1 - X0) / NX
  const dyw = 2 / NY
  const zs = HHv / RRv
  const c4: GP[] = [grid[0], grid[0], grid[0], grid[0]]
  const contour = (lv: number) => {
    let first = true
    let px = 0
    let py = 0
    for (let e = 0; e < 4; e++) {
      const A = c4[e]
      const B = c4[(e + 1) % 4]
      if ((A.z - lv) * (B.z - lv) < 0) {
        const u = (lv - A.z) / (B.z - A.z)
        const x = A.X + (B.X - A.X) * u
        const y = A.Y + (B.Y - A.Y) * u
        if (first) {
          px = x
          py = y
          first = false
        } else {
          seg(px, py, x, y)
          first = true
        }
      }
    }
  }
  const has = (lv: number) => {
    for (let e = 0; e < 4; e++) if ((c4[e].z - lv) * (c4[(e + 1) % 4].z - lv) < 0) return true
    return false
  }

  let hit = -1
  for (let n = 0; n < cellOrder.length; n++) {
    const c = cellOrder[n]
    const iy = (c / NX) | 0
    const ix = c - iy * NX
    const i1 = iy * (NX + 1) + ix
    const i4 = i1 + NX + 1
    const p1 = grid[i1]
    const p2 = grid[i1 + 1]
    const p3 = grid[i4 + 1]
    const p4 = grid[i4]
    c4[0] = p1
    c4[1] = p2
    c4[2] = p3
    c4[3] = p4
    const z = (p1.z + p2.z + p3.z + p4.z) / 4
    const gx = ((p2.z + p3.z - (p1.z + p4.z)) / 2 / dxw) * zs
    const gy = ((p3.z + p4.z - (p1.z + p2.z)) / 2 / dyw) * zs
    const nn = Math.hypot(gx, gy, 1)
    const sh = ((-gx * Lx - gy * Ly + Lz) / nn / Ln - 0.75) * 22
    const az = Math.abs(z)
    const k = Math.min(1, az / 0.85)
    let fill: string
    if (az < 0.015) fill = tone(48, 9, Math.max(80, Math.min(95, 91 + sh * 0.3)))
    else if (z > 0) fill = tone(216, 56, Math.max(24, Math.min(95, 91 - k * 52 + sh)))
    else fill = tone(12, 58, Math.max(26, Math.min(95, 91 - k * 48 + sh)))

    ctx.beginPath()
    ctx.moveTo(p1.X, p1.Y)
    ctx.lineTo(p2.X, p2.Y)
    ctx.lineTo(p3.X, p3.Y)
    ctx.lineTo(p4.X, p4.Y)
    ctx.closePath()
    if (hover) {
      cellPts[0] = p1.X
      cellPts[1] = p1.Y
      cellPts[2] = p2.X
      cellPts[3] = p2.Y
      cellPts[4] = p3.X
      cellPts[5] = p3.Y
      cellPts[6] = p4.X
      cellPts[7] = p4.Y
      if (pointInPoly(hover.x, hover.y, cellPts)) hit = c
    }
    ctx.fillStyle = fill
    ctx.fill()
    ctx.strokeStyle = fill
    ctx.lineWidth = 0.6
    ctx.lineJoin = 'round'
    ctx.stroke()

    if (z < -0.004) {
      // zero plane drawn translucently above the part of the surface below it
      ctx.beginPath()
      ctx.moveTo(p1.X0, p1.Y0)
      ctx.lineTo(p2.X0, p2.Y0)
      ctx.lineTo(p3.X0, p3.Y0)
      ctx.lineTo(p4.X0, p4.Y0)
      ctx.closePath()
      ctx.globalAlpha = 0.42
      ctx.fillStyle = C.paper
      ctx.fill()
      ctx.globalAlpha = 1
      ctx.beginPath()
      let any = false
      if (ix % 4 === 0) {
        seg(p1.X0, p1.Y0, p4.X0, p4.Y0)
        any = true
      }
      if (iy % 4 === 0) {
        seg(p1.X0, p1.Y0, p2.X0, p2.Y0)
        any = true
      }
      if (ix === NX - 1) {
        seg(p2.X0, p2.Y0, p3.X0, p3.Y0)
        any = true
      }
      if (iy === NY - 1) {
        seg(p4.X0, p4.Y0, p3.X0, p3.Y0)
        any = true
      }
      if (any) {
        ctx.strokeStyle = C.neutral
        ctx.lineWidth = 0.5
        ctx.stroke()
      }
    }

    let anyC = false
    for (const lv of LEVELS) if (has(lv)) anyC = true
    if (anyC) {
      ctx.beginPath()
      for (const lv of LEVELS) contour(lv)
      ctx.strokeStyle = z > 0 ? tone(216, 56, 30) : tone(12, 58, 32)
      ctx.globalAlpha = 0.85
      ctx.lineWidth = 0.7
      ctx.stroke()
      ctx.globalAlpha = 1
    }
    if (has(0)) {
      ctx.beginPath()
      contour(0)
      ctx.strokeStyle = C.ink
      ctx.lineWidth = 1
      ctx.setLineDash([3, 2.5])
      ctx.stroke()
      ctx.setLineDash([])
    }
    if (iy === sliceRow) {
      const xa = X0 + ((X1 - X0) * ix) / NX
      const xb = X0 + ((X1 - X0) * (ix + 1)) / NX
      ctx.beginPath()
      seg3(xa, sliceY, f(xa, sliceS), xb, sliceY, f(xb, sliceS))
      ctx.strokeStyle = C.ink
      ctx.lineWidth = 1.6
      ctx.lineCap = 'round'
      ctx.stroke()
      ctx.lineCap = 'butt'
    }
  }

  if (hit >= 0 && hover) {
    const iy = (hit / NX) | 0
    const ix = hit - iy * NX
    const row = Math.round(sOf(-1 + (2 * (iy + 0.5)) / NY))
    const col = Math.round(((ix + 0.5) / NX) * (S.obi.length - 1))
    const bp = (v: number) => (v >= 0 ? '+' : '−') + Math.abs(v).toFixed(2) + ' bp'
    offer({
      key: 'c' + row + ':' + col,
      x: hover.x,
      y: hover.y,
      title: 'Imbalance ' + (S.obi[col] >= 0 ? '+' : '−') + Math.abs(S.obi[col]).toFixed(1) + ', spread ' + ticks(row),
      lines: ['forecast ' + bp(S.forecast[row][col]), 'what happened ' + bp(S.actual[row][col]), 'average of ' + S.n[row][col].toLocaleString('en-GB') + ' moments'],
    })
  } else offer(null)

  // floor ticks
  for (const v of [-1, -0.5, 0, 0.5, 1]) {
    line(ctx, projX(v, 1), projY(v, 1, FL), projX(v, 1.05), projY(v, 1.05, FL), C.muted, 0.75)
    text(ctx, sgn(v), projX(v, 1.16), projY(v, 1.16, FL) + 5, { size: 12, fill: C.ink3, family: FONT.mono, anchor: 'middle' })
  }
  for (let sv = 0; sv < ROWS; sv++) {
    const Y = yOf(sv)
    line(ctx, projX(-1, Y), projY(-1, Y, FL), projX(-1.05, Y), projY(-1.05, Y, FL), C.muted, 0.75)
    text(ctx, S.spreads[sv], projX(-1.13, Y), projY(-1.11, Y, FL) + 5, { size: 12, fill: C.ink3, family: FONT.mono, anchor: 'middle' })
  }
  const lab = { size: 13, fill: C.ink, family: FONT.mono }
  text(ctx, 'IMBALANCE', projX(0.25, 1.32), projY(0.25, 1.32, FL) + 7, { ...lab, anchor: 'middle' })
  text(ctx, 'SPREAD (TICKS)', projX(-1.16, yOf(1.5)) - 14, projY(-1.16, yOf(1.5), FL) + 22, { ...lab, anchor: 'end', short: 'SPREAD' })
  text(ctx, m > 0.5 ? 'FORECAST MOVE' : 'ACTUAL MOVE', zbX - 40, ztY - 30, lab)
  text(ctx, 'next second, in bp', zbX - 40, ztY - 15, { size: 11, fill: C.muted, family: FONT.mono, minor: true })

  // inset: section at the current spread
  const small = { size: 12, fill: C.ink3 }
  text(ctx, 'AT A SPREAD OF ' + ticks(sliceR).toUpperCase(), 852, 34, {
    size: 12,
    fill: C.muted,
    ls: 0.06,
    short: 'SPREAD: ' + ticks(sliceR).toUpperCase(),
  })
  line(ctx, 852, 46, 1076, 46, C.rule, 1)
  line(ctx, 852, 166, 1076, 166, C.rule, 1)
  line(ctx, 852, 106, 1076, 106, C.axis, 0.75, [2, 3])
  line(ctx, 964, 50, 964, 162, C.rule, 0.75)
  const IX0 = 856
  const IX1 = 1072
  const IYm = 106
  const IH = 54
  const ix = (x: number) => IX0 + ((IX1 - IX0) * (x + 1)) / 2
  ctx.beginPath()
  S.obi.forEach((x, i) => {
    const Y = IYm - S.forecast[sliceR][i] * IH
    if (i) ctx.lineTo(ix(x), Y)
    else ctx.moveTo(ix(x), Y)
  })
  ctx.strokeStyle = C.ink
  ctx.lineWidth = 1.6
  ctx.stroke()
  S.obi.forEach((x, i) => {
    const v = S.actual[sliceR][i]
    ctx.beginPath()
    ctx.arc(ix(x), IYm - v * IH, 3.5, 0, Math.PI * 2)
    ctx.fillStyle = v >= 0 ? C.bid : C.ask
    ctx.fill()
  })
  text(ctx, '−1', 852, 184, { ...small, family: FONT.mono })
  text(ctx, 'imbalance', 964, 184, { ...small, family: FONT.mono, anchor: 'middle' })
  text(ctx, '+1', 1076, 184, { ...small, family: FONT.mono, anchor: 'end' })
  line(ctx, 852, 206, 874, 206, C.ink, 1.6)
  text(ctx, 'forecast', 880, 210, small)
  for (const [x, c] of [[962, C.ask], [972, C.bid]] as const) {
    ctx.beginPath()
    ctx.arc(x, 206, 3.5, 0, Math.PI * 2)
    ctx.fillStyle = c
    ctx.fill()
  }
  text(ctx, 'what happened', 982, 210, { ...small, short: 'actual' })

  // key
  text(ctx, 'KEY', 852, 262, { size: 12, fill: C.muted, ls: 0.06 })
  line(ctx, 852, 272, 1076, 272, C.rule, 1)
  const keys = [tone(12, 58, 44), tone(12, 58, 76), tone(48, 9, 91), tone(216, 56, 76), tone(216, 56, 40)]
  keys.forEach((k, i) => {
    ctx.fillStyle = k
    ctx.fillRect(852 + 22 * i, 286, 22, 12)
  })
  text(ctx, 'fall', 852, 316, small)
  text(ctx, 'rise', 962, 316, { ...small, anchor: 'end' })
  line(ctx, 852, 338, 874, 338, C.ink, 1, [3, 2.5])
  text(ctx, 'no move', 882, 342, small)
  line(ctx, 852, 362, 874, 362, C.ink, 1.6)
  text(ctx, 'section shown above', 882, 366, { ...small, short: 'section' })
  line(ctx, 852, 386, 874, 386, C.neutral, 0.75)
  text(ctx, 'zero plane, where it lies above', 882, 390, { ...small, short: 'zero plane (above)' })
  text(ctx, 'the surface', 882, 406, { ...small, minor: true })
}

export default function ForecastSurface3D() {
  useTheme()
  const [target, setTarget] = useState<0 | 1>(1)
  const [still, setStill] = useState(() => prefersReducedMotion())
  const [pinS, setPinS] = useState<number | null>(null)
  const morph = useRef({ m: 1, last: 0 })
  const { tip, offer } = useTip()
  const orbitRef = useRef<ReturnType<typeof useOrbit> | null>(null)
  const { canvasRef, repaint, toLogical, toPercent } = useCanvasFigure({
    width: W,
    height: H,
    stack: { width: 840, panels: STACK },
    running: !still,
    draw: (ctx, ms) => {
      const st = morph.current
      if (still) st.m = target
      else {
        const dt = Math.max(0, ms - st.last)
        const step = dt / TICK_MS / 20
        st.m = st.m < target ? Math.min(target, st.m + step) : Math.max(target, st.m - step)
      }
      st.last = ms
      const o = orbitRef.current
      drawSurface(ctx, ms / TICK_MS, st.m, o ? o.view.current : { yaw: 0, pitch: 0, zoom: 1 }, o?.hover.current ?? null, offer, pinS)
    },
  })
  const orbit = useOrbit(canvasRef, { width: W, onChange: () => repaint(), yawRange: [-1.4, 1.4], toLogical })
  useLayoutEffect(() => {
    orbitRef.current = orbit
  })
  const aria =
    `Surface of the average ${target ? 'LightGBM forecast' : 'actual move'} of the mid-price over the next second, in basis points, by order-book imbalance and spread. ` +
    `At a one-tick spread the forecast runs from ${S.forecast[0][0].toFixed(2)} to ${S.forecast[0][9].toFixed(2)} and the actual move from ${S.actual[0][0].toFixed(2)} to ${S.actual[0][9].toFixed(2)}. ` +
    `At spreads of five to eight ticks the forecast runs from ${S.forecast[3][0].toFixed(2)} to ${S.forecast[3][9].toFixed(2)}. An inset compares both at one spread.`
  return (
    <div className="fig-imb">
      <div className="fig-stage">
        <canvas
          ref={canvasRef}
          className="fig-canvas fig-orbit"
          tabIndex={0}
          role="img"
          aria-roledescription="interactive 3-D chart"
          aria-label={aria + ' Drag or use the arrow keys to rotate.'}
        />
        <CanvasTip tip={tip} width={W} height={H} toPercent={toPercent} />
      </div>
      <div className="fig-ctl">
        <div role="group" aria-label="Surface shown" className="seg-group">
          <button type="button" className="btn btn-seg" aria-pressed={target === 1} onClick={() => setTarget(1)}>
            Forecast
          </button>
          <button type="button" className="btn btn-seg" aria-pressed={target === 0} onClick={() => setTarget(0)}>
            What happened
          </button>
        </div>
        <div className="ctl-inline">
          <label htmlFor="imb-spread" className="ctl-label">
            Section at spread
          </label>
          <input
            id="imb-spread"
            className="range"
            type="range"
            min={0}
            max={ROWS - 1}
            step={1}
            value={pinS ?? 0}
            aria-valuetext={pinS === null ? 'sweeping automatically' : ticks(pinS)}
            onChange={(e) => setPinS(Number(e.target.value))}
          />
          <output htmlFor="imb-spread" className="mono gb-val">
            {pinS === null ? 'all in turn' : ticks(pinS)}
          </output>
        </div>
        <div className="btn-row">
          <button
            type="button"
            className="btn"
            onClick={() => {
              setStill(!still)
              if (still) setPinS(null)
            }}
          >
            {still ? 'Play' : 'Pause'}
          </button>
          <ViewControls moved={orbit.moved} onReset={orbit.reset} />
        </div>
      </div>
    </div>
  )
}
