import { useLayoutEffect, useRef, useState } from 'react'
import { CanvasTip, ViewControls } from '../components/FigureKit'
import { pointInPoly, useOrbit, useTip, type Tip, type View } from '../lib/orbit'
import { FONT, line, text, useCanvasFigure } from '../lib/canvas'
import { prefersReducedMotion } from '../lib/motion'
import { C, tone, useTheme } from '../lib/theme'

// Port of ImbalanceSurface3D.dc.html: an ILLUSTRATIVE partial-dependence
// surface (hypothesis, not model output) of the predicted next-second mid move
// against OBI_1 and spread, with contours, a zero contour, a moving section
// and an inset. Canvas; rotation and section sweep use continuous time
// (t = ms / 90); the surface morph eases over 20 ticks as in the mockup.

const W = 1100
const H = 520
/** Phone layout: the surface, then the inset and key below it. */
const STACK = [
  { x: 0, y: 0, w: 840, h: 520 },
  { x: 840, y: 0, w: 260, h: 420, maxScale: 1.6 },
]
const TICK_MS = 90
const NX = 33
const NY = 24
const CX = 428
const CY = 258
const RR = 262
const E = 0.38
const HH = 96
const FL = -1.0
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
  const f = (x: number, s: number) => {
    const A = 0.5 * Math.tanh(2.2 * x)
    const B =
      Math.tanh(2.2 * x) * Math.exp(-(s - 1) / 3) +
      0.07 * Math.sin(3.2 * x) * Math.cos(1.4 * (s - 1)) * Math.exp(-(s - 1) / 5)
    return (1 - m) * A + m * B
  }
  const sOf = (Y: number) => 1 + (Y + 1) * 3.5
  const yOf = (s: number) => -1 + (2 * (s - 1)) / 7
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
      const X = -1 + (2 * ix) / NX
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

  const sliceS = slicePin ?? 4.5 - 3.5 * Math.cos(t * 0.021)
  const sliceY = yOf(sliceS)
  const sliceRow = Math.min(NY - 1, Math.max(0, Math.floor(((sliceY + 1) / 2) * NY)))

  // frame
  ctx.beginPath()
  for (const v of [-0.5, 0, 0.5]) seg3(v, -1, FL, v, 1, FL)
  for (const sv of [2, 4, 6]) seg3(-1, yOf(sv), FL, 1, yOf(sv), FL)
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
  const dxw = 2 / NX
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
      const xa = -1 + (2 * ix) / NX
      const xb = -1 + (2 * (ix + 1)) / NX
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
    const obi = -1 + (2 * (ix + 0.5)) / NX
    const spr = sOf(-1 + (2 * (iy + 0.5)) / NY)
    const z = f(obi, spr)
    offer({
      key: 'c' + hit + ':' + z.toFixed(2),
      x: hover.x,
      y: hover.y,
      title: z > 0.015 ? 'Expected rise' : z < -0.015 ? 'Expected fall' : 'No expected move',
      lines: [
        'OBI₁ ' + (obi >= 0 ? '+' : '−') + Math.abs(obi).toFixed(2) + ' · spread ' + spr.toFixed(1) + ' ticks',
        'predicted Δmid ' + (z >= 0 ? '+' : '−') + Math.abs(z).toFixed(2) + ' (normalised)',
        'illustrative hypothesis',
      ],
    })
  } else offer(null)

  // floor ticks
  for (const v of [-1, -0.5, 0, 0.5, 1]) {
    line(ctx, projX(v, 1), projY(v, 1, FL), projX(v, 1.05), projY(v, 1.05, FL), C.muted, 0.75)
    text(ctx, sgn(v), projX(v, 1.16), projY(v, 1.16, FL) + 5, { size: 12, fill: C.ink3, family: FONT.mono, anchor: 'middle' })
  }
  for (const sv of [1, 2, 4, 6, 8]) {
    const Y = yOf(sv)
    line(ctx, projX(-1, Y), projY(-1, Y, FL), projX(-1.05, Y), projY(-1.05, Y, FL), C.muted, 0.75)
    text(ctx, String(sv), projX(-1.11, Y), projY(-1.11, Y, FL) + 5, { size: 12, fill: C.ink3, family: FONT.mono, anchor: 'middle' })
  }
  const lab = { size: 13, fill: C.ink, family: FONT.mono }
  text(ctx, 'OBI₁', projX(0.25, 1.3), projY(0.25, 1.3, FL) + 5, { ...lab, anchor: 'middle' })
  text(ctx, 'SPREAD (TICKS)', projX(-1.16, yOf(5)) - 4, projY(-1.16, yOf(5), FL) + 22, { ...lab, anchor: 'end', short: 'SPREAD' })
  text(ctx, 'PREDICTED Δmid', zbX - 40, ztY - 30, lab)
  text(ctx, 'normalised units', zbX - 40, ztY - 15, { size: 11, fill: C.muted, family: FONT.mono, minor: true })

  // inset: section at the current spread
  const small = { size: 12, fill: C.ink3 }
  text(ctx, 'SECTION AT SPREAD = ' + sliceS.toFixed(1) + ' TICKS', 852, 34, {
    size: 12,
    fill: C.muted,
    ls: 0.06,
    short: 'SPREAD = ' + sliceS.toFixed(1) + ' TICKS',
  })
  line(ctx, 852, 46, 1076, 46, C.rule, 1)
  line(ctx, 852, 166, 1076, 166, C.rule, 1)
  line(ctx, 852, 106, 1076, 106, C.axis, 0.75, [2, 3])
  line(ctx, 964, 50, 964, 162, C.rule, 0.75)
  const IX0 = 856
  const IX1 = 1072
  const IYm = 106
  const IH = 54
  const curve = (sv: number, col: string, w: number, dash: number[] | null) => {
    ctx.beginPath()
    for (let i = 0; i <= 48; i++) {
      const x = -1 + (2 * i) / 48
      const X = IX0 + ((IX1 - IX0) * i) / 48
      const Y = IYm - f(x, sv) * IH
      if (i) ctx.lineTo(X, Y)
      else ctx.moveTo(X, Y)
    }
    ctx.strokeStyle = col
    ctx.lineWidth = w
    ctx.setLineDash(dash ?? [])
    ctx.stroke()
    ctx.setLineDash([])
  }
  curve(1, C.muted, 0.75, [4, 3])
  curve(8, C.muted, 0.75, [1, 3])
  curve(sliceS, C.ink, 1.6, null)
  const dotObi = Math.sin(t * 0.05)
  const dz = f(dotObi, sliceS)
  ctx.beginPath()
  ctx.arc(IX0 + ((IX1 - IX0) * (dotObi + 1)) / 2, IYm - dz * IH, 3.5, 0, Math.PI * 2)
  ctx.fillStyle = dz >= 0 ? C.bid : C.ask
  ctx.fill()
  text(ctx, '−1', 852, 184, { ...small, family: FONT.mono })
  text(ctx, 'OBI₁', 964, 184, { ...small, family: FONT.mono, anchor: 'middle' })
  text(ctx, '+1', 1076, 184, { ...small, family: FONT.mono, anchor: 'end' })
  line(ctx, 852, 206, 874, 206, C.muted, 0.75, [4, 3])
  text(ctx, 'spread 1 tick', 880, 210, { ...small, short: '1 tick' })
  line(ctx, 970, 206, 992, 206, C.muted, 0.75, [1, 3])
  text(ctx, '8 ticks', 998, 210, small)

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
  text(ctx, 'zero contour', 882, 342, small)
  line(ctx, 852, 362, 874, 362, C.ink, 1.6)
  text(ctx, 'moving section (inset above)', 882, 366, { ...small, short: 'moving section' })
  line(ctx, 852, 386, 874, 386, C.neutral, 0.75)
  text(ctx, 'zero plane, where it lies above', 882, 390, { ...small, short: 'zero plane (above)' })
  text(ctx, 'the surface', 882, 406, { ...small, minor: true })
}

export default function ImbalanceSurface3D() {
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
  const on = target === 0
  const aria =
    'Illustrative partial-dependence surface, not model output: predicted next-second mid-price move as a function of order-book imbalance OBI one (minus one to plus one) and spread in ticks (one to eight). Predicted rises are blue and above the zero plane, predicted falls are vermilion and below it. ' +
    (on
      ? 'Imbalance-only view: the same S-shaped effect of imbalance at every spread.'
      : 'With interaction: the effect of imbalance is strong at a one-tick spread and fades as the spread widens.') +
    ' An inset plots the cross-section at the current spread.'
  return (
    <div className="fig-imb">
      <div className="fig-head">
        <div>
          <div className="fig-kicker">Partial dependence (expected shape) · next-second mid move</div>
          <div className="fig-imb-title">Hypothesis: imbalance should matter most when the spread is tight</div>
        </div>
        <div role="group" aria-label="Surface shown" className="seg-group">
          <button type="button" className="btn btn-seg" aria-pressed={on} onClick={() => setTarget(0)}>
            Imbalance only
          </button>
          <button type="button" className="btn btn-seg" aria-pressed={!on} onClick={() => setTarget(1)}>
            With interaction
          </button>
        </div>
      </div>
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
      <div className="fig-panel">
        <div className="ctl-grid">
          <label htmlFor="imb-spread" className="ctl-label">
            SECTION AT SPREAD
          </label>
          <div className="ctl-inline">
            <input
              id="imb-spread"
              className="range"
              type="range"
              min={1}
              max={8}
              step={0.5}
              value={pinS ?? 1}
              aria-valuetext={pinS === null ? 'sweeping automatically' : pinS + ' ticks'}
              onChange={(e) => setPinS(Number(e.target.value))}
            />
            <output htmlFor="imb-spread" className="mono gb-val">
              {pinS === null ? 'sweep' : pinS.toFixed(1) + ' ticks'}
            </output>
            <button type="button" className="btn btn-sq btn-sm" aria-pressed={pinS === null} onClick={() => setPinS(null)}>
              Auto sweep
            </button>
          </div>
        </div>
        <div className="fig-bar">
          <ViewControls moved={orbit.moved} onReset={orbit.reset} extra={' · hover to read the prediction'} />
          <button type="button" className="btn btn-ghost" aria-pressed={still} onClick={() => setStill(!still)}>
            {still ? 'Resume motion' : 'Pause motion'}
          </button>
        </div>
      </div>
      <div className="fig-foot">
        <div>
          Illustrative partial-dependence surface showing the shape we expect; the real one is computed from the trained
          LightGBM model at milestone M7 and may not look like this.
        </div>
        <div className="mono small">Illustrative · not model output</div>
      </div>
    </div>
  )
}
