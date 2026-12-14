import { useRef, useState } from 'react'
import { FONT, line, polyPath, text, useCanvasFigure } from '../lib/canvas'
import { prefersReducedMotion } from '../lib/motion'

// Port of QueueTowers3D.dc.html: an illustrative price-time-priority
// simulation. Ten price levels as 3-D towers of resting orders; our order
// joins the back of the best-bid queue and moves forward as trades consume the
// front and cancels remove orders mid-queue. The simulation steps every 80 ms
// (as in the mockup); the camera sway and drawing run every animation frame.

const W = 1100
const H = 540
const TICK_MS = 80

interface Order {
  id: number
  size: number
  orig: number
  ds: number // displayed size, eased toward size
  flash: number
  out: boolean
  hit?: boolean
  ours: boolean
  filled: boolean
}
interface LogEntry {
  k: string
  kc: string
  txt: string
}
interface SimState {
  L: Order[][]
  coolBid: number
  coolAsk: number
  trade: { level: number; sell: boolean; size: number; age: number } | null
  log: LogEntry[]
  filled: number
  ahead0: number
}

const levelName = (i: number) => (i < 5 ? 'bid ' + (5 - i) : 'ask ' + (i - 4))

class QueueSim {
  loop = 0
  seed = 0
  nextId = 1
  tick = 0
  S!: SimState

  constructor() {
    this.reset()
  }

  rnd() {
    this.seed = (this.seed + 0x6d2b79f5) | 0
    let a = this.seed
    a = Math.imul(a ^ (a >>> 15), a | 1)
    a ^= a + Math.imul(a ^ (a >>> 7), a | 61)
    return ((a ^ (a >>> 14)) >>> 0) / 4294967296
  }
  ri(lo: number, hi: number) {
    return lo + Math.floor(this.rnd() * (hi - lo + 1))
  }
  newOrder(size: number, ours = false): Order {
    return { id: this.nextId++, size, orig: size, ds: 0, flash: 0, out: false, ours, filled: false }
  }

  reset() {
    this.loop += 1
    this.seed = 1000 + this.loop * 7919
    this.nextId = 1
    const L: Order[][] = Array.from({ length: 10 }, () => [])
    for (let i = 0; i < 10; i++) {
      if (i === 4) continue
      const dist = i < 5 ? 4 - i : i - 5
      const target = this.ri(12, 26) + dist * 2
      let tot = 0
      while (tot < target) {
        const s = this.ri(1, 7)
        L[i].push(this.newOrder(s))
        tot += s
      }
    }
    let ahead = 0
    const aim = this.ri(22, 27)
    while (ahead < aim) {
      const s = this.ri(2, 7)
      L[4].push(this.newOrder(s))
      ahead += s
    }
    L[4].push(this.newOrder(3, true))
    L[4].push(this.newOrder(this.ri(2, 5)))
    this.S = { L, coolBid: 22, coolAsk: 38, trade: null, log: [], filled: 0, ahead0: ahead }
  }

  pushLog(k: string, kc: string, txt: string) {
    this.S.log.unshift({ k, kc, txt })
    if (this.S.log.length > 5) this.S.log.length = 5
  }
  liveTotal(q: Order[]) {
    let s = 0
    for (const o of q) if (!o.out) s += o.size
    return s
  }
  occupancy(q: Order[]) {
    let s = 0
    for (const o of q) s += Math.max(o.size, o.ds)
    return s
  }
  pickLevel() {
    const w = [1, 1.3, 1.7, 2.3, 3.2, 3.2, 2.3, 1.7, 1.3, 1]
    let r = this.rnd() * 18
    let i = 0
    while (i < 9 && r >= w[i]) {
      r -= w[i]
      i++
    }
    return i
  }

  trade(level: number) {
    const S = this.S
    const q = S.L[level]
    const total = this.liveTotal(q)
    const size = Math.min(this.ri(3, 9), total - 2)
    if (size < 1) return
    let rem = size
    let fill = false
    for (const o of q) {
      if (rem <= 0) break
      if (o.out || o.size <= 0 || o.filled) continue
      const take = Math.min(o.size, rem)
      rem -= take
      o.flash = 7
      o.size -= take
      if (o.ours) {
        if (o.size === 0) {
          o.size = o.orig
          o.filled = true
          fill = true
        }
      } else if (o.size === 0) {
        o.out = true
        o.hit = true
      }
    }
    const sell = level === 4
    S.trade = { level, sell, size, age: 0 }
    this.pushLog('TRADE', sell ? '#B4442C' : '#1F4E99', (sell ? 'sell ' : 'buy ') + size + ' lots hits ' + levelName(level))
    if (fill) {
      S.filled = 1
      this.pushLog('FILL', '#B4442C', 'our 3 lots at bid 1')
    }
  }

  add() {
    const i = this.pickLevel()
    const q = this.S.L[i]
    const s = this.ri(1, 7)
    if (this.occupancy(q) + s > 42) return
    q.push(this.newOrder(s))
    this.pushLog('ADD', '#4A4D55', s + ' lots joins back, ' + levelName(i))
  }

  cancel() {
    const i = this.pickLevel()
    const q = this.S.L[i]
    if (this.liveTotal(q) < 8) return
    const cand: number[] = []
    let first = true
    for (let k = 0; k < q.length; k++) {
      const o = q[k]
      if (o.out || o.size <= 0) continue
      if (first) {
        first = false
        continue
      }
      if (!o.ours) cand.push(k)
    }
    if (!cand.length) return
    const o = q[cand[Math.floor(this.rnd() * cand.length)]]
    const s = o.size
    o.out = true
    o.size = 0
    this.pushLog('CANCEL', '#4A4D55', s + ' lots mid-queue, ' + levelName(i))
  }

  step() {
    this.tick++
    const S = this.S
    for (let i = 0; i < 10; i++) {
      const q = S.L[i]
      for (const o of q) {
        const k = o.size < o.ds ? 0.24 : 0.2
        o.ds += (o.size - o.ds) * k
        if (Math.abs(o.size - o.ds) < 0.01) o.ds = o.size
        if (o.flash > 0) o.flash -= 1
      }
      S.L[i] = q.filter((o) => !(o.size === 0 && o.ds < 0.04))
    }
    if (S.trade) {
      S.trade.age += 1
      if (S.trade.age > 16) S.trade = null
    }
    if (S.filled > 0) {
      S.filled += 1
      if (S.filled === 16) for (const o of S.L[4]) if (o.ours) o.size = 0
      if (S.filled > 34) this.reset()
      return
    }
    S.coolBid -= 1
    S.coolAsk -= 1
    if (S.coolBid <= 0) {
      this.trade(4)
      S.coolBid = this.ri(15, 24)
    } else if (S.coolAsk <= 0) {
      this.trade(5)
      S.coolAsk = this.ri(24, 40)
    }
    if (this.rnd() < 0.16) this.add()
    if (this.rnd() < 0.07) this.cancel()
  }
}

type Pt = [number, number]

function drawTowers(ctx: CanvasRenderingContext2D, sim: QueueSim, t: number) {
  const S = sim.S
  const a = -0.3 + 0.1 * Math.sin(t * 0.012)
  const ca = Math.cos(a)
  const sa = Math.sin(a)
  const SC = 72
  const CX = 552
  const CY = 398
  const K = 0.42
  const DC = 14
  const HL = 0.068
  const GZ = 0.024
  const HW = 0.28
  const P = (x: number, y: number, z: number): Pt => {
    const xr = x * ca - y * sa
    const yr = x * sa + y * ca
    const f = DC / (DC + yr)
    return [CX + xr * SC * f, CY - (yr * K + z) * SC * f]
  }
  const flat = (arr: Pt[]) => arr.flatMap((p) => p)
  const area = (arr: Pt[]) => {
    let s = 0
    for (let i = 0; i < arr.length; i++) {
      const p = arr[i]
      const n = arr[(i + 1) % arr.length]
      s += p[0] * n[1] - n[0] * p[1]
    }
    return s
  }
  const lx = (i: number) => (i < 5 ? -(1.0 + (4 - i)) : 1.0 + (i - 5))
  const camX = -DC * sa
  const poly = (pts: Pt[], fill: string | null, stroke: string | null, w = 1, dash: number[] | null = null) => {
    polyPath(ctx, flat(pts))
    if (fill) {
      ctx.fillStyle = fill
      ctx.fill()
    }
    if (stroke) {
      ctx.strokeStyle = stroke
      ctx.lineWidth = w
      ctx.lineJoin = 'round'
      if (dash) ctx.setLineDash(dash)
      ctx.stroke()
      if (dash) ctx.setLineDash([])
    }
  }

  ctx.fillStyle = '#FDFDFB'
  ctx.fillRect(0, 0, W, H)
  poly([P(-5.75, -1.0, 0), P(5.75, -1.0, 0), P(5.75, 0.95, 0), P(-5.75, 0.95, 0)], '#F4F3EE', '#E3E2DC', 1)
  for (let i = 0; i < 10; i++) {
    const x = lx(i)
    const best = i === 4 || i === 5
    poly([P(x - HW, -HW, 0), P(x + HW, -HW, 0), P(x + HW, HW, 0), P(x - HW, HW, 0)], null, best ? '#9A9DA4' : '#D3D1C9', 0.8)
  }
  const m1 = P(0, -1.0, 0)
  const m2 = P(0, 0.95, 0)
  line(ctx, m1[0], m1[1], m2[0], m2[1], '#6B6E76', 0.8, [3, 3])
  text(ctx, 'mid', m1[0], m1[1] + 18, { size: 11, fill: '#4A4D55', family: FONT.mono, anchor: 'middle' })

  // FRONT / BACK axis
  const ab = P(-5.5, -HW, 0)
  const at = P(-5.5, -HW, 2.7)
  line(ctx, ab[0], ab[1], ab[0], at[1] + 6, '#6B6E76', 1)
  poly([[ab[0], at[1]], [ab[0] - 4, at[1] + 9], [ab[0] + 4, at[1] + 9]], '#6B6E76', null)
  const tx = ab[0] - 10
  text(ctx, 'FRONT', tx, ab[1] - 16, { size: 12, fill: '#16181D', weight: 600, ls: 0.06, anchor: 'end' })
  text(ctx, 'fills first', tx, ab[1] - 1, { size: 12, fill: '#4A4D55', anchor: 'end' })
  text(ctx, 'BACK', tx, at[1] + 6, { size: 12, fill: '#16181D', weight: 600, ls: 0.06, anchor: 'end' })
  text(ctx, 'new orders join', tx, at[1] + 21, { size: 12, fill: '#4A4D55', anchor: 'end' })

  // towers, far to near
  const order = [0, 1, 2, 3, 4, 5, 6, 7, 8, 9].sort((u, v) => Math.abs(lx(v) - camX) - Math.abs(lx(u) - camX))
  let tagAnchor: Pt | null = null
  let ourOrder: Order | null = null
  const filledPhase = S.filled > 0
  for (const i of order) {
    const x = lx(i)
    const q = S.L[i]
    const bid = i < 5
    const hue = bid ? 216 : 12
    const sat = bid ? 56 : 58
    const stroke = bid ? 'hsl(216,50%,30%)' : 'hsl(12,55%,30%)'
    let z0 = 0
    for (const o of q) {
      const h = o.ds * HL
      if (h - GZ > 0.008) {
        const za = z0 + GZ
        const zb = z0 + h
        const c = [
          P(x - HW, -HW, za), P(x + HW, -HW, za), P(x + HW, HW, za), P(x - HW, HW, za),
          P(x - HW, -HW, zb), P(x + HW, -HW, zb), P(x + HW, HW, zb), P(x - HW, HW, zb),
        ]
        const faces: { v: Pt[]; kind: 'front' | 'right' | 'back' | 'left' }[] = [
          { v: [c[0], c[1], c[5], c[4]], kind: 'front' },
          { v: [c[1], c[2], c[6], c[5]], kind: 'right' },
          { v: [c[2], c[3], c[7], c[6]], kind: 'back' },
          { v: [c[3], c[0], c[4], c[7]], kind: 'left' },
        ]
        const tone = (((o.id * 37) % 7) - 3) * 1.3
        let fill: { top: string; front: string; right: string; left: string }
        let s = stroke
        let w = 0.6
        let da: number[] | null = null
        if (o.ours) {
          s = '#B4442C'
          w = 1.6
          fill = o.filled
            ? { top: 'hsl(12,58%,62%)', front: '#B4442C', right: 'hsl(12,58%,36%)', left: 'hsl(12,58%,42%)' }
            : { top: 'hsl(12,80%,96%)', front: 'hsl(12,70%,90%)', right: 'hsl(12,60%,80%)', left: 'hsl(12,60%,84%)' }
          if (!o.filled && o.flash > 0)
            fill = { top: 'hsl(12,70%,84%)', front: 'hsl(12,60%,74%)', right: 'hsl(12,55%,62%)', left: 'hsl(12,55%,66%)' }
        } else if (o.out && !o.hit) {
          fill = { top: '#F4F3EE', front: '#ECEBE6', right: '#E3E2DC', left: '#E6E5DF' }
          s = '#8A8D94'
          da = [2, 2]
        } else {
          const d = o.flash > 0 || o.hit ? 26 : 0
          const Lc = (base: number) => `hsl(${hue},${sat}%,${Math.round(base + tone - d)}%)`
          fill = { top: Lc(86), front: Lc(70), right: Lc(57), left: Lc(63) }
        }
        for (const fc of faces) {
          if (area(fc.v) < 0) poly(fc.v, fc.kind === 'back' ? fill.front : fill[fc.kind], s, w, da)
        }
        poly([c[4], c[5], c[6], c[7]], fill.top, s, w, da)
        if (o.ours) {
          ourOrder = o
          tagAnchor = P(x + HW, -HW, (za + zb) / 2)
        }
      }
      z0 += h
    }
  }

  // level labels
  for (let i = 0; i < 10; i++) {
    const lp = P(lx(i), -1.0, 0)
    const best = i === 4 || i === 5
    text(ctx, levelName(i), lp[0], lp[1] + 18, {
      size: 12,
      fill: best ? '#16181D' : '#4A4D55',
      weight: best ? 600 : 400,
      anchor: 'middle',
    })
  }

  // trade arrow
  if (S.trade) {
    const T = S.trade
    const from = T.sell ? 0.86 : -0.86
    const to = T.sell ? -0.66 : 0.66
    const yy = -0.6
    const pr = Math.min(1, T.age / 4)
    const xe = from + (to - from) * pr
    const p1 = P(from, yy, 0)
    const p2 = P(xe, yy, 0)
    const dir = T.sell ? -1 : 1
    const lp = P(0, yy, 0)
    const col = T.sell ? '#B4442C' : '#1F4E99'
    ctx.globalAlpha = T.age < 10 ? 1 : Math.max(0, 1 - (T.age - 10) / 6)
    line(ctx, p1[0], p1[1], p2[0], p2[1], col, 1.5)
    poly([[p2[0] + dir * 2, p2[1]], [p2[0] - dir * 7, p2[1] - 4], [p2[0] - dir * 7, p2[1] + 4]], col, null)
    text(ctx, (T.sell ? 'sell ' : 'buy ') + T.size, lp[0], lp[1] + 17, { size: 12, fill: col, family: FONT.mono, anchor: 'middle' })
    ctx.globalAlpha = 1
  }

  // tag on our order
  const anchor = tagAnchor as Pt | null
  const our = ourOrder as Order | null
  if (anchor && our) {
    const [ax, ay] = anchor
    line(ctx, ax + 3, ay, ax + 16, ay, '#B4442C', 1)
    ctx.beginPath()
    ctx.arc(ax + 3, ay, 2, 0, Math.PI * 2)
    ctx.fillStyle = '#B4442C'
    ctx.fill()
    const tx2 = ax + 20
    if (filledPhase) {
      const ring = 4 + Math.min(S.filled, 14) * 2.2
      ctx.globalAlpha = Math.max(0, 1 - Math.min(S.filled, 14) / 14)
      ctx.beginPath()
      ctx.arc(ax + 3, ay, ring, 0, Math.PI * 2)
      ctx.strokeStyle = '#B4442C'
      ctx.lineWidth = 1
      ctx.stroke()
      ctx.globalAlpha = 1
      text(ctx, 'FILLED', tx2, ay + 6, { size: 17, fill: '#B4442C', weight: 500, ls: 0.06, family: FONT.mono })
    } else {
      text(ctx, 'our order', tx2, ay + 1, { size: 13, fill: '#B4442C', weight: 600 })
    }
    const sub = filledPhase
      ? our.orig + ' lots'
      : our.size < our.orig
        ? our.size + '/' + our.orig + ' left'
        : our.orig + ' lots'
    text(ctx, sub, tx2, ay + (filledPhase ? 21 : 15), { size: 11, fill: '#B4442C', family: FONT.mono })
  }

  // volume ahead of us
  let ahead = 0
  let nAhead = 0
  let found: Order | null = null
  for (const o of S.L[4]) {
    if (o.ours) {
      found = o
      break
    }
    if (!o.out && o.size > 0) {
      ahead += o.size
      nAhead += 1
    }
  }
  if (!found || found.filled) {
    ahead = 0
    nAhead = 0
  }
  const prog = S.ahead0 > 0 ? Math.max(0, Math.min(1, 1 - ahead / S.ahead0)) : 1
  text(ctx, 'VOLUME AHEAD OF US', 24, 38, { size: 12, fill: '#6B6E76', weight: 500, ls: 0.06 })
  text(ctx, String(ahead), 24, 80, { size: 36, fill: '#16181D', family: FONT.mono })
  ctx.font = `400 36px ${FONT.mono}`
  const aw = ctx.measureText(String(ahead)).width
  text(ctx, ahead === 1 ? 'lot' : 'lots', 24 + aw + 8, 80, { size: 15, fill: '#3D4048', family: FONT.mono })
  line(ctx, 24, 96, 264, 96, '#E3E2DC', 3)
  line(ctx, 24, 96, 24 + 240 * (filledPhase ? 1 : prog), 96, '#B4442C', 3)
  text(
    ctx,
    filledPhase ? 'filled: 3 lots at bid 1' : nAhead + (nAhead === 1 ? ' order' : ' orders') + ' ahead, drains front-first',
    24,
    118,
    { size: 12, fill: '#4A4D55', family: FONT.mono },
  )

  // order-flow log
  text(ctx, 'ORDER FLOW, NEWEST FIRST', 808, 38, { size: 12, fill: '#6B6E76', weight: 500, ls: 0.06 })
  S.log.forEach((e, k) => {
    const y = 60 + k * 19
    text(ctx, e.k, 808, y, { size: 12, fill: e.kc, family: FONT.mono })
    text(ctx, e.txt, 872, y, { size: 12, fill: k === 0 ? '#16181D' : '#4A4D55', family: FONT.mono })
  })
}

export default function QueueTowers3D() {
  const [paused, setPaused] = useState(() => prefersReducedMotion())
  // Reduced motion starts on a static, representative frame 40 steps in (as in
  // the mockup). The simulation is a mutable object, so it lives in a ref and
  // is created lazily on first paint (outside render).
  const [startTick] = useState(() => (prefersReducedMotion() ? 40 : 0))
  const simRef = useRef<QueueSim | null>(null)
  const getSim = () => (simRef.current ??= new QueueSim())
  const { canvasRef, timeRef, repaint } = useCanvasFigure({
    width: W,
    height: H,
    running: !paused,
    initialTime: startTick * TICK_MS,
    draw: (ctx, ms) => {
      const sim = getSim()
      const target = Math.floor(ms / TICK_MS)
      // catch up at most a few steps per frame; the very first paint may need startTick steps
      let n = 0
      const cap = sim.tick === 0 ? Math.max(4, startTick) : 4
      while (sim.tick < target && n++ < cap) sim.step()
      if (sim.tick < target) sim.tick = target // after a long stall, don't fast-forward
      drawTowers(ctx, sim, ms / TICK_MS)
    },
  })
  const restart = () => {
    const sim = getSim()
    sim.reset()
    sim.tick = Math.floor(timeRef.current / TICK_MS)
    repaint()
  }
  return (
    <div className="fig-towers">
      <div className="fig-scroll" tabIndex={0} role="region" aria-label="Figure 3 animation, scrolls horizontally">
        <canvas
          ref={canvasRef}
          className="fig-canvas"
          style={{ aspectRatio: `${W} / ${H}` }}
          role="img"
          aria-label="Illustrative simulation of price-time priority in a matching engine. Ten price levels around the mid are drawn as three-dimensional towers, bids in blue on the left and asks in vermilion on the right. Each block is one resting order, its height proportional to size, with the front of the queue at the bottom. Market sells consume the best bid from the front, new orders join at the top, cancels remove blocks mid-queue, and our order, outlined in vermilion, moves forward until it is filled."
        />
      </div>
      <div className="fig-controls fig-controls-rule">
        <div className="fig-note">
          <span className="strong">Illustrative simulation of price-time priority.</span> Each block is one resting
          order; height is proportional to size; the front of each queue is at the bottom.{' '}
          <span className="swatches">
            <span>
              <i className="sw" style={{ background: 'hsl(216,56%,57%)' }} />
              bids
            </span>
            <span>
              <i className="sw" style={{ background: 'hsl(12,58%,57%)' }} />
              asks
            </span>
            <span>
              <i className="sw sw-ours" />
              our order
            </span>
          </span>
        </div>
        <div className="btn-row">
          <button type="button" className="btn btn-ghost" onClick={() => setPaused(!paused)}>
            {paused ? 'Play' : 'Pause'}
          </button>
          <button type="button" className="btn btn-ghost" onClick={restart}>
            Restart
          </button>
        </div>
      </div>
    </div>
  )
}
