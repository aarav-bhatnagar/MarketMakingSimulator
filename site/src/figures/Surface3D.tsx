import { useLayoutEffect, useRef, useState } from 'react'
import { CanvasTip, ViewControls } from '../components/FigureKit'
import { FONT, text, useCanvasFigure } from '../lib/canvas'
import { useReducedMotion } from '../lib/motion'
import { pointInPoly, useOrbit, type Tip, type View, useTip } from '../lib/orbit'

// Port of Surface3D.dc.html: a hand-rolled rotating 3-D surface of order-book
// depth (painter's algorithm over a 34 x 26 quad mesh). Illustrative shape,
// not replayed data. One canvas, drawn every animation frame; the mockup's
// 90 ms tick becomes continuous time (t = ms / 90).

const W = 800
const H = 460
const NX = 34
const NY = 26
const TICK_MS = 90

interface Pt {
  X: number
  Y: number
  z: number
  yr: number
  side: number
}

const colorCache = new Map<string, string>()
const hsl = (h: number, s: number, l: number) => {
  const k = h * 1000 + l
  const key = String(k) + s
  let c = colorCache.get(key)
  if (!c) {
    c = `hsl(${h},${s}%,${l}%)`
    colorCache.set(key, c)
  }
  return c
}

// Reused buffers: (NX+1)*(NY+1) points, NX*NY quads.
const pts: Pt[] = Array.from({ length: (NX + 1) * (NY + 1) }, () => ({ X: 0, Y: 0, z: 0, yr: 0, side: 0 }))
const quadOrder = new Int32Array(NX * NY)
const quadDepth = new Float64Array(NX * NY)

const quadPts = new Float64Array(8)

function drawSurface(
  ctx: CanvasRenderingContext2D,
  t: number,
  dark: boolean,
  v: View,
  hover: { x: number; y: number } | null,
  offer: (t: Tip | null) => void,
) {
  const bg = dark ? '#07090C' : '#FDFDFB'
  const ink = dark ? '#7F8A99' : '#6B6E76'
  ctx.fillStyle = bg
  ctx.fillRect(0, 0, W, H)

  const a = -0.55 + 0.32 * Math.sin(t * 0.018) + v.yaw
  const ca = Math.cos(a)
  const sa = Math.sin(a)
  const ph = t * 0.045
  for (let iy = 0; iy <= NY; iy++) {
    for (let ix = 0; ix <= NX; ix++) {
      const x = -1 + (2 * ix) / NX
      const y = -1 + (2 * iy) / NY
      const tt = y * 2.2 + ph
      const mid = 0.2 * Math.sin(tt * 1.3) + 0.08 * Math.sin(tt * 3.1 + 1)
      const d = x - mid
      const ad = Math.abs(d)
      let z = 0
      if (ad > 0.06) {
        z = 0.5 * Math.exp(-ad * 2.4) * (0.78 + 0.22 * Math.sin(ix * 1.7 + tt * 2))
        z += 0.32 * Math.exp(-Math.pow(ad - 0.55, 2) / 0.004) * (0.5 + 0.5 * Math.sin(tt * 0.8 + (d < 0 ? 0 : 2.5)))
      }
      const xr = x * ca - y * sa
      const yr = x * sa + y * ca
      const p = pts[iy * (NX + 1) + ix]
      p.X = 400 + xr * 270 * v.zoom
      p.Y = 260 + (30 + yr * 105 * (1 + v.pitch) - z * 200 * (1 - 0.35 * v.pitch)) * v.zoom
      p.z = z
      p.yr = yr
      p.side = d < 0 ? 0 : 1
    }
  }
  for (let iy = 0; iy < NY; iy++) {
    for (let ix = 0; ix < NX; ix++) {
      const q = iy * NX + ix
      const i1 = iy * (NX + 1) + ix
      const i4 = i1 + NX + 1
      quadDepth[q] = (pts[i1].yr + pts[i1 + 1].yr + pts[i4 + 1].yr + pts[i4].yr) / 4
      quadOrder[q] = q
    }
  }
  quadOrder.sort((u, v) => quadDepth[u] - quadDepth[v])

  ctx.lineWidth = 0.5
  ctx.strokeStyle = bg
  ctx.lineJoin = 'miter'
  let hit = -1
  let hitZ = 0
  for (let n = 0; n < quadOrder.length; n++) {
    const q = quadOrder[n]
    const iy = (q / NX) | 0
    const ix = q - iy * NX
    const i1 = iy * (NX + 1) + ix
    const i4 = i1 + NX + 1
    const p1 = pts[i1]
    const p2 = pts[i1 + 1]
    const p3 = pts[i4 + 1]
    const p4 = pts[i4]
    const z = (p1.z + p2.z + p3.z + p4.z) / 4
    const side = p1.side + p2.side + p3.side + p4.side >= 2 ? 1 : 0
    const k = Math.min(1, z / 0.55)
    let f: string
    if (z < 0.004) f = dark ? '#151A22' : '#ECEBE6'
    else if (dark) f = side ? hsl(32, 88, Math.round(16 + k * 50)) : hsl(205, 80, Math.round(16 + k * 50))
    else f = side ? hsl(12, 58, Math.round(90 - k * 48)) : hsl(216, 56, Math.round(90 - k * 52))
    ctx.beginPath()
    ctx.moveTo(p1.X, p1.Y)
    ctx.lineTo(p2.X, p2.Y)
    ctx.lineTo(p3.X, p3.Y)
    ctx.lineTo(p4.X, p4.Y)
    ctx.closePath()
    ctx.fillStyle = f
    ctx.fill()
    ctx.stroke()
    if (hover) {
      quadPts[0] = p1.X
      quadPts[1] = p1.Y
      quadPts[2] = p2.X
      quadPts[3] = p2.Y
      quadPts[4] = p3.X
      quadPts[5] = p3.Y
      quadPts[6] = p4.X
      quadPts[7] = p4.Y
      if (pointInPoly(hover.x, hover.y, quadPts)) {
        hit = q
        hitZ = z
      }
    }
  }
  if (hit >= 0 && hover) {
    const iy = (hit / NX) | 0
    const ix = hit - iy * NX
    const p = pts[iy * (NX + 1) + ix]
    // x in [-1, 1] spans about 40 ticks; d = x - mid in the same units
    const x = -1 + (2 * (ix + 0.5)) / NX
    const tt = (-1 + (2 * (iy + 0.5)) / NY) * 2.2 + ph
    const mid = 0.2 * Math.sin(tt * 1.3) + 0.08 * Math.sin(tt * 3.1 + 1)
    const ticks = Math.round(Math.abs(x - mid) * 20)
    const side = p.side ? 'Ask side (sellers)' : 'Bid side (buyers)'
    const depth = Math.round(hitZ * 200)
    offer({
      key: hit + ':' + depth,
      x: hover.x,
      y: hover.y,
      title: hitZ < 0.004 ? 'Inside the spread' : side,
      lines: [
        hitZ < 0.004 ? 'no resting orders here' : ticks + ' ticks from the mid',
        hitZ < 0.004 ? 'the valley between bids and asks' : 'resting size ' + depth + ' (illustrative units)',
        'time: ' + iy + ' steps back',
      ],
    })
  } else offer(null)

  const lbl = { size: 12, fill: ink, family: FONT.mono }
  text(ctx, 'PRICE →', 24, 440, lbl)
  text(ctx, '← TIME', 776, 440, { ...lbl, anchor: 'end' })
  text(ctx, 'DEPTH ↑', 24, 28, lbl)
}

export default function Surface3D({ theme = 'light' }: { theme?: 'light' | 'dark' }) {
  const reduced = useReducedMotion()
  const [paused, setPaused] = useState(false)
  const dark = theme === 'dark'
  const wrap = useRef<HTMLDivElement>(null)
  const { tip, offer } = useTip()
  const orbitRef = useRef<ReturnType<typeof useOrbit> | null>(null)
  const { canvasRef, repaint } = useCanvasFigure({
    width: W,
    height: H,
    running: !reduced && !paused,
    draw: (ctx, ms) => {
      const o = orbitRef.current
      drawSurface(ctx, ms / TICK_MS, dark, o ? o.view.current : { yaw: 0, pitch: 0, zoom: 1 }, o?.hover.current ?? null, offer)
    },
  })
  const orbit = useOrbit(canvasRef, { width: W, onChange: () => repaint(), yawRange: [-1.6, 1.6] })
  useLayoutEffect(() => {
    orbitRef.current = orbit
  })
  return (
    <div ref={wrap} className="fig-surface" style={{ background: dark ? '#07090C' : '#FDFDFB' }}>
      <div className="fig-stage">
        <canvas
          ref={canvasRef}
          className="fig-canvas fig-orbit"
          tabIndex={0}
          style={{ aspectRatio: `${W} / ${H}` }}
          role="img"
          aria-roledescription="interactive 3-D chart"
          aria-label="Three-dimensional surface of order book depth: price across, time receding, size as height, bids blue and asks orange. Illustrative shape, not replayed data. Drag or use the arrow keys to rotate; plus and minus zoom."
        />
        <CanvasTip tip={tip} width={W} height={H} />
      </div>
      <div className="fig-controls">
        <ViewControls moved={orbit.moved} onReset={orbit.reset} extra={' · hover to read the depth'} />
        {!reduced && (
          <button type="button" className="btn btn-ghost" aria-pressed={paused} onClick={() => setPaused(!paused)}>
            {paused ? 'Resume motion' : 'Pause motion'}
          </button>
        )}
      </div>
    </div>
  )
}
