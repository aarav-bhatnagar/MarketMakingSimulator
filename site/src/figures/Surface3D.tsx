import { useLayoutEffect, useRef, useState } from 'react'
import { CanvasTip, ViewControls } from '../components/FigureKit'
import { useCanvasFigure } from '../lib/canvas'
import { useReducedMotion } from '../lib/motion'
import { pointInPoly, useOrbit, type Tip, type View, useTip } from '../lib/orbit'
import { C, tone, useTheme } from '../lib/theme'

// Port of Surface3D.dc.html: a hand-rolled rotating 3-D surface of order-book
// depth (painter's algorithm over a 54 x 38 quad mesh). Illustrative shape,
// not replayed data. One canvas, drawn every animation frame; the mockup's
// 90 ms tick becomes continuous time (t = ms / 90).

const NX = 54
const NY = 38
const TICK_MS = 90

interface Pt {
  X: number
  Y: number
  z: number
  yr: number
  side: number
}


// Reused buffers: (NX+1)*(NY+1) points, NX*NY quads.
const pts: Pt[] = Array.from({ length: (NX + 1) * (NY + 1) }, () => ({ X: 0, Y: 0, z: 0, yr: 0, side: 0 }))
const quadOrder = new Int32Array(NX * NY)
const quadDepth = new Float64Array(NX * NY)

const quadPts = new Float64Array(8)

function drawSurface(
  ctx: CanvasRenderingContext2D,
  W: number,
  H: number,
  t: number,
  v: View,
  hover: { x: number; y: number } | null,
  offer: (t: Tip | null) => void,
) {
  const bg = C.paper
  ctx.fillStyle = bg
  ctx.fillRect(0, 0, W, H)

  const a = -0.55 + 0.32 * Math.sin(t * 0.018) + v.yaw
  const ca = Math.cos(a)
  const sa = Math.sin(a)
  const ph = t * 0.045
  // The surface fills its box: wide on a desktop, compact on a phone.
  const kx = Math.min(W * 0.375, H * 1.05)
  const ky = H * 0.25
  const kz = H * 0.5
  const cy = H * 0.58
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
        z = 0.5 * Math.exp(-ad * 2.4) * (0.78 + 0.22 * Math.sin(x * 28.9 + tt * 2))
        z += 0.32 * Math.exp(-Math.pow(ad - 0.55, 2) / 0.004) * (0.5 + 0.5 * Math.sin(tt * 0.8 + (d < 0 ? 0 : 2.5)))
      }
      const xr = x * ca - y * sa
      const yr = x * sa + y * ca
      const p = pts[iy * (NX + 1) + ix]
      p.X = W / 2 + xr * kx * v.zoom
      p.Y = cy + (yr * ky * (1 + v.pitch) - z * kz * (1 - 0.35 * v.pitch)) * v.zoom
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
    if (z < 0.004) f = C.grid
    else f = side ? tone(12, 58, Math.round(90 - k * 48)) : tone(216, 56, Math.round(90 - k * 52))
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
        hitZ < 0.004 ? 'no resting orders' : ticks + ' ticks from the mid',
        ...(hitZ < 0.004 ? [] : ['resting size ' + depth + ' (illustrative)']),
      ],
    })
  } else offer(null)

}

/** Figure 1, the opening view. It fills the box given by `.hero-stage` in index.css. */
export default function Surface3D() {
  useTheme()
  const box = useRef<HTMLDivElement>(null)
  const [size, setSize] = useState({ w: 0, h: 0 })
  useLayoutEffect(() => {
    const el = box.current
    if (!el) return
    const upd = () => setSize({ w: el.clientWidth, h: el.clientHeight })
    upd()
    const ro = new ResizeObserver(upd)
    ro.observe(el)
    return () => ro.disconnect()
  }, [])
  return (
    <div ref={box} className="hero-stage">
      {size.w > 0 && <SurfaceCanvas W={size.w} H={size.h} />}
    </div>
  )
}

function SurfaceCanvas({ W, H }: { W: number; H: number }) {
  const reduced = useReducedMotion()
  const [paused, setPaused] = useState(false)
  const { tip, offer } = useTip()
  const orbitRef = useRef<ReturnType<typeof useOrbit> | null>(null)
  const { canvasRef, repaint } = useCanvasFigure({
    width: W,
    height: H,
    running: !reduced && !paused,
    draw: (ctx, ms) => {
      const o = orbitRef.current
      drawSurface(ctx, W, H, ms / TICK_MS, o ? o.view.current : { yaw: 0, pitch: 0, zoom: 1 }, o?.hover.current ?? null, offer)
    },
  })
  const orbit = useOrbit(canvasRef, { width: W, onChange: () => repaint(), yawRange: [-1.6, 1.6] })
  useLayoutEffect(() => {
    orbitRef.current = orbit
  })
  return (
    <>
      <canvas
        ref={canvasRef}
        className="fig-canvas fig-orbit"
        tabIndex={0}
        role="img"
        aria-roledescription="interactive 3-D chart"
        aria-label="Three-dimensional surface of order book depth: price across, time receding, size as height, bids blue and asks orange. Illustrative shape, not replayed data. Drag or use the arrow keys to rotate; plus and minus zoom."
      />
      <CanvasTip tip={tip} width={W} height={H} />
      <div className="hero-bar">
        <span className="hero-key">
          <span><i className="sw" style={{ background: tone(216, 56, 50) }} />Bids</span>
          <span><i className="sw" style={{ background: tone(12, 58, 52) }} />Asks</span>
          <span className="hide-s">Price across, time receding, size as height</span>
          <span className="tag">Illustrative</span>
        </span>
        <span className="btn-row">
          <ViewControls moved={orbit.moved} onReset={orbit.reset} />
          {!reduced && (
            <button type="button" className="btn" onClick={() => setPaused(!paused)}>
              {paused ? 'Play' : 'Pause'}
            </button>
          )}
        </span>
      </div>
    </>
  )
}
