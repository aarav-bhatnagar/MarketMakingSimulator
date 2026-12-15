import { useEffect, useLayoutEffect, useRef, useState } from 'react'
import { CanvasTip, ViewControls } from '../components/FigureKit'
import { pointInPoly, useOrbit, useTip, type Tip, type View } from '../lib/orbit'
import { FONT, fitSize, line, polyPath, text, useCanvasFigure } from '../lib/canvas'
import { prefersReducedMotion, useReducedMotion } from '../lib/motion'
import { C, shade as lit, useTheme } from '../lib/theme'

/** SPEC §5 cancel-position model: where an L2 size decrease removes phantom volume. */
export type CancelModel = 'front' | 'uniform' | 'back'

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
  cancelModel: CancelModel = 'uniform'
  /** Random order flow on; off while the reader steps events by hand. */
  auto = true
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
    this.pushLog('TRADE', sell ? C.ask : C.bid, (sell ? 'sell ' : 'buy ') + size + ' lots hits ' + levelName(level))
    if (fill) {
      S.filled = 1
      this.pushLog('FILL', C.ask, 'our 3 lots at bid 1')
    }
  }

  add() {
    this.addAt(this.pickLevel())
  }

  /** Remove one resting exchange order at level i, placed by the cancel model. */
  cancelAt(i: number): boolean {
    const live = this.S.L[i].filter((o) => !o.out && o.size > 0 && !o.ours)
    if (live.length < 2) return false
    let o: Order
    if (this.cancelModel === 'front') o = live[0]
    else if (this.cancelModel === 'back') o = live[live.length - 1]
    else {
      // uniform: volume-weighted random over the queue (pro-rata in expectation)
      let tot = 0
      for (const x of live) tot += x.size
      let r = this.rnd() * tot
      o = live[live.length - 1]
      for (const x of live) {
        r -= x.size
        if (r < 0) {
          o = x
          break
        }
      }
    }
    const s = o.size
    o.out = true
    o.size = 0
    const where = this.cancelModel === 'front' ? 'from the front' : this.cancelModel === 'back' ? 'from the back' : 'at random'
    this.pushLog('CANCEL', C.ink3, s + ' lots ' + where + ', ' + levelName(i))
    return true
  }

  cancel() {
    const i = this.pickLevel()
    if (this.liveTotal(this.S.L[i]) < 8) return
    this.cancelAt(i)
  }

  addAt(i: number, s = this.ri(1, 7)): boolean {
    const q = this.S.L[i]
    if (this.occupancy(q) + s > 42) return false
    q.push(this.newOrder(s))
    this.pushLog('ADD', C.ink3, s + ' lots joins back, ' + levelName(i))
    return true
  }

  /** Lots resting ahead of our order at bid 1, or null once it has filled. */
  ahead(): number | null {
    let a = 0
    for (const o of this.S.L[4]) {
      if (o.ours) return o.filled ? null : a
      if (!o.out && o.size > 0) a += o.size
    }
    return null
  }

  /** Jump displayed sizes to their targets (reduced motion, manual steps). */
  snap() {
    for (const q of this.S.L) for (const o of q) o.ds = o.size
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
    if (!this.auto) return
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

function drawTowers(
  ctx: CanvasRenderingContext2D,
  sim: QueueSim,
  t: number,
  v: View,
  hover: { x: number; y: number } | null,
  offer: (t: Tip | null) => void,
) {
  const S = sim.S
  const a = -0.3 + 0.1 * Math.sin(t * 0.012) + v.yaw
  const ca = Math.cos(a)
  const sa = Math.sin(a)
  const SC = 72 * v.zoom
  const CX = 552
  const CY = 398 - (v.zoom - 1) * 120
  const K = Math.max(0.12, 0.42 + v.pitch * 0.45)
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

  ctx.fillStyle = C.paper
  ctx.fillRect(0, 0, W, H)
  poly([P(-5.75, -1.0, 0), P(5.75, -1.0, 0), P(5.75, 0.95, 0), P(-5.75, 0.95, 0)], C.band, C.rule, 1)
  for (let i = 0; i < 10; i++) {
    const x = lx(i)
    const best = i === 4 || i === 5
    poly([P(x - HW, -HW, 0), P(x + HW, -HW, 0), P(x + HW, HW, 0), P(x - HW, HW, 0)], null, best ? C.neutral : C.soft, 0.8)
  }
  const m1 = P(0, -1.0, 0)
  const m2 = P(0, 0.95, 0)
  line(ctx, m1[0], m1[1], m2[0], m2[1], C.muted, 0.8, [3, 3])
  text(ctx, 'mid', m1[0], m1[1] + 18, { size: 11, fill: C.ink3, family: FONT.mono, anchor: 'middle', minor: true })

  // FRONT / BACK axis
  const ab = P(-5.5, -HW, 0)
  const at = P(-5.5, -HW, 2.7)
  line(ctx, ab[0], ab[1], ab[0], at[1] + 6, C.muted, 1)
  poly([[ab[0], at[1]], [ab[0] - 4, at[1] + 9], [ab[0] + 4, at[1] + 9]], C.muted, null)
  const tx = ab[0] - 10
  text(ctx, 'FRONT', tx, ab[1] - 16, { size: 12, fill: C.ink, weight: 600, ls: 0.06, anchor: 'end' })
  text(ctx, 'fills first', tx, ab[1] - 1, { size: 12, fill: C.ink3, anchor: 'end', minor: true })
  text(ctx, 'BACK', tx, at[1] + 6, { size: 12, fill: C.ink, weight: 600, ls: 0.06, anchor: 'end' })
  text(ctx, 'new orders join', tx, at[1] + 21, { size: 12, fill: C.ink3, anchor: 'end', minor: true })

  // towers, far to near
  const order = [0, 1, 2, 3, 4, 5, 6, 7, 8, 9].sort((u, v) => Math.abs(lx(v) - camX) - Math.abs(lx(u) - camX))
  let tagAnchor: Pt | null = null
  let ourOrder: Order | null = null
  const filledPhase = S.filled > 0
  let hitTip: Tip | null = null
  for (const i of order) {
    const x = lx(i)
    const q = S.L[i]
    const bid = i < 5
    const hue = bid ? 216 : 12
    const sat = bid ? 56 : 58
    const stroke = bid ? lit(216, 50, 30) : lit(12, 55, 30)
    let z0 = 0
    let lotsAhead = 0
    let pos = 0
    for (const o of q) {
      const live = !o.out && o.size > 0
      if (live) pos += 1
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
          s = C.ask
          w = 1.6
          fill = o.filled
            ? { top: lit(12, 58, 62), front: C.ask, right: lit(12, 58, 36), left: lit(12, 58, 42) }
            : { top: lit(12, 80, 96), front: lit(12, 70, 90), right: lit(12, 60, 80), left: lit(12, 60, 84) }
          if (!o.filled && o.flash > 0)
            fill = { top: lit(12, 70, 84), front: lit(12, 60, 74), right: lit(12, 55, 62), left: lit(12, 55, 66) }
        } else if (o.out && !o.hit) {
          fill = { top: C.band, front: C.grid, right: C.rule, left: C.face }
          s = C.neutralD
          da = [2, 2]
        } else {
          const d = o.flash > 0 || o.hit ? 26 : 0
          const Lc = (base: number) => lit(hue, sat, Math.round(base + tone - d))
          fill = { top: Lc(86), front: Lc(70), right: Lc(57), left: Lc(63) }
        }
        for (const fc of faces) {
          if (area(fc.v) < 0) poly(fc.v, fc.kind === 'back' ? fill.front : fill[fc.kind], s, w, da)
        }
        poly([c[4], c[5], c[6], c[7]], fill.top, s, w, da)
        if (hover && live) {
          const faces2 = [[c[4], c[5], c[6], c[7]], ...faces.map((f) => f.v)]
          if (faces2.some((f) => pointInPoly(hover.x, hover.y, flat(f))))
            hitTip = {
              key: 'o' + o.id + ':' + lotsAhead + ':' + o.size,
              x: hover.x,
              y: hover.y,
              title: (o.ours ? 'Our order' : 'Exchange order') + ' · ' + levelName(i),
              lines: [
                o.size + ' lots' + (o.ours && o.filled ? ', filled' : ''),
                'position ' + pos + ' in the queue',
                lotsAhead + ' lots ahead of it',
              ],
            }
        }
        if (o.ours) {
          ourOrder = o
          tagAnchor = P(x + HW, -HW, (za + zb) / 2)
        }
      }
      z0 += h
      if (live) lotsAhead += o.size
    }
  }

  offer(hitTip)

  // level labels
  for (let i = 0; i < 10; i++) {
    const lp = P(lx(i), -1.0, 0)
    const best = i === 4 || i === 5
    text(ctx, levelName(i), lp[0], lp[1] + 18, {
      size: 12,
      fill: best ? C.ink : C.ink3,
      weight: best ? 600 : 400,
      anchor: 'middle',
      minor: !best,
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
    const col = T.sell ? C.ask : C.bid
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
    line(ctx, ax + 3, ay, ax + 16, ay, C.ask, 1)
    ctx.beginPath()
    ctx.arc(ax + 3, ay, 2, 0, Math.PI * 2)
    ctx.fillStyle = C.ask
    ctx.fill()
    const tx2 = ax + 20
    if (filledPhase) {
      const ring = 4 + Math.min(S.filled, 14) * 2.2
      ctx.globalAlpha = Math.max(0, 1 - Math.min(S.filled, 14) / 14)
      ctx.beginPath()
      ctx.arc(ax + 3, ay, ring, 0, Math.PI * 2)
      ctx.strokeStyle = C.ask
      ctx.lineWidth = 1
      ctx.stroke()
      ctx.globalAlpha = 1
      text(ctx, 'FILLED', tx2, ay + 6, { size: 17, fill: C.ask, weight: 500, ls: 0.06, family: FONT.mono })
    } else {
      text(ctx, 'our order', tx2, ay + 1, { size: 13, fill: C.ask, weight: 600 })
    }
    const sub = filledPhase
      ? our.orig + ' lots'
      : our.size < our.orig
        ? our.size + '/' + our.orig + ' left'
        : our.orig + ' lots'
    text(ctx, sub, tx2, ay + (filledPhase ? 21 : 15), { size: 11, fill: C.ask, family: FONT.mono, minor: true })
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
  text(ctx, 'VOLUME AHEAD OF US', 24, 38, { size: 12, fill: C.muted, weight: 500, ls: 0.06 })
  text(ctx, String(ahead), 24, 80, { size: 36, fill: C.ink, family: FONT.mono })
  ctx.font = `400 ${fitSize(36)}px ${FONT.mono}`
  const aw = ctx.measureText(String(ahead)).width
  text(ctx, ahead === 1 ? 'lot' : 'lots', 24 + aw + 8, 80, { size: 15, fill: C.ink2, family: FONT.mono })
  line(ctx, 24, 96, 264, 96, C.rule, 3)
  line(ctx, 24, 96, 24 + 240 * (filledPhase ? 1 : prog), 96, C.ask, 3)
  text(
    ctx,
    filledPhase ? 'filled: 3 lots at bid 1' : nAhead + (nAhead === 1 ? ' order' : ' orders') + ' ahead, drains front-first',
    24,
    118,
    { size: 12, fill: C.ink3, family: FONT.mono, minor: true },
  )

  // order-flow log
  text(ctx, 'ORDER FLOW, NEWEST FIRST', 808, 38, { size: 12, fill: C.muted, weight: 500, ls: 0.06, minor: true })
  S.log.forEach((e, k) => {
    const y = 60 + k * 19
    text(ctx, e.k, 808, y, { size: 12, fill: e.kc, family: FONT.mono, minor: true })
    text(ctx, e.txt, 872, y, { size: 12, fill: k === 0 ? C.ink : C.ink3, family: FONT.mono, minor: true })
  })
}

const MODELS: { k: CancelModel; label: string; note: string }[] = [
  { k: 'front', label: 'front', note: 'optimistic' },
  { k: 'uniform', label: 'uniform', note: 'default' },
  { k: 'back', label: 'back', note: 'pessimistic' },
]

export default function QueueTowers3D() {
  useTheme()
  const reduced = useReducedMotion()
  // `auto` = random order flow. Reduced motion starts with it off, on a static,
  // representative frame 40 steps in (as in the mockup).
  const [auto, setAuto] = useState(() => !prefersReducedMotion())
  const [settling, setSettling] = useState(false)
  const [model, setModel] = useState<CancelModel>('uniform')
  const [ahead, setAhead] = useState<number | null>(null)
  const [change, setChange] = useState<string>(
    'Pause the flow, then send one event at a time and watch the number of lots ahead of our order.',
  )
  const [startTick] = useState(() => (prefersReducedMotion() ? 40 : 0))
  const simRef = useRef<QueueSim | null>(null)
  const getSim = () => (simRef.current ??= new QueueSim())
  const lastAhead = useRef<number | null | undefined>(undefined)
  const { tip, offer } = useTip()
  const orbitRef = useRef<ReturnType<typeof useOrbit> | null>(null)
  const { canvasRef, timeRef, repaint } = useCanvasFigure({
    width: W,
    height: H,
    running: auto || (settling && !reduced),
    initialTime: startTick * TICK_MS,
    draw: (ctx, ms) => {
      const sim = getSim()
      sim.auto = auto
      const target = Math.floor(ms / TICK_MS)
      // catch up at most a few steps per frame; the very first paint may need startTick steps
      let n = 0
      const cap = sim.tick === 0 ? Math.max(4, startTick) : 4
      while (sim.tick < target && n++ < cap) sim.step()
      if (sim.tick < target) sim.tick = target // after a long stall, don't fast-forward
      const o = orbitRef.current
      drawTowers(ctx, sim, ms / TICK_MS, o ? o.view.current : { yaw: 0, pitch: 0, zoom: 1 }, o?.hover.current ?? null, offer)
      const a = sim.ahead()
      if (a !== lastAhead.current) {
        lastAhead.current = a
        setAhead(a)
      }
    },
  })
  const orbit = useOrbit(canvasRef, { width: W, onChange: () => repaint(), yawRange: [-1.1, 1.1] })
  useLayoutEffect(() => {
    orbitRef.current = orbit
  })

  useEffect(() => {
    if (!settling) return
    const id = window.setTimeout(() => setSettling(false), 1400)
    return () => window.clearTimeout(id)
  }, [settling])

  const restart = () => {
    const sim = getSim()
    sim.reset()
    sim.tick = Math.floor(timeRef.current / TICK_MS)
    if (reduced) sim.snap()
    setChange('Restarted: our 3-lot order has just joined the back of the bid-1 queue.')
    repaint()
  }
  const chooseModel = (k: CancelModel) => {
    setModel(k)
    getSim().cancelModel = k
  }
  const stepEvent = (kind: 'trade' | 'cancel' | 'add') => {
    const sim = getSim()
    sim.auto = false
    setAuto(false)
    if (sim.S.filled > 0) {
      setChange('Our order has already filled. Press Restart to queue again.')
      return
    }
    const before = sim.ahead() ?? 0
    let ok = true
    if (kind === 'trade') sim.trade(4)
    else if (kind === 'cancel') ok = sim.cancelAt(4)
    else ok = sim.addAt(4)
    if (reduced) sim.snap()
    const after = sim.ahead()
    const d = after === null ? before : before - after
    let msg: string
    if (!ok) msg = kind === 'cancel' ? 'Too few orders left at bid 1 to cancel.' : 'Bid 1 is full in this drawing; try a trade.'
    else if (after === null) msg = 'A market sell reached our order: FILLED. Everything ahead of us traded first.'
    else if (kind === 'trade')
      msg = `A market sell ate ${d} lots from the front of the queue: ${before} → ${after} lots ahead of us.`
    else if (kind === 'add') msg = `A new order joined behind us. Nothing ahead changed: still ${after} lots ahead.`
    else if (d > 0)
      msg = `A cancel (${model} model) removed ${d} lots in front of us: ${before} → ${after} lots ahead.`
    else msg = `A cancel (${model} model) came from behind us, so our place did not improve: still ${after} lots ahead.`
    setChange(msg)
    setSettling(true)
    repaint()
  }

  return (
    <div className="fig-towers">
      <div className="fig-stage">
        <canvas
          ref={canvasRef}
          className="fig-canvas fig-orbit"
          tabIndex={0}
          style={{ aspectRatio: `${W} / ${H}` }}
          role="img"
          aria-roledescription="interactive 3-D chart"
          aria-label="Illustrative simulation of price-time priority in a matching engine. Ten price levels around the mid are drawn as three-dimensional towers, bids in blue on the left and asks in vermilion on the right. Each block is one resting order, its height proportional to size, with the front of the queue at the bottom. Market sells consume the best bid from the front, new orders join at the top, cancels remove blocks, and our order, outlined in vermilion, moves forward until it is filled. Drag or use the arrow keys to rotate."
        />
        <CanvasTip tip={tip} width={W} height={H} />
      </div>
      <div className="fig-panel">
        <dl className="readouts" aria-live="polite">
          <div>
            <dt>Volume ahead of us</dt>
            <dd>{ahead === null ? 'filled' : ahead + ' lots'}</dd>
          </div>
          <div>
            <dt>Cancel model</dt>
            <dd>{model}</dd>
          </div>
          <div>
            <dt>Order flow</dt>
            <dd>{auto ? 'random, playing' : 'paused, by hand'}</dd>
          </div>
        </dl>
        <p className="change-line" aria-live="polite">
          <span className="k">WHAT JUST HAPPENED</span>
          {change}
        </p>
        <div className="ctl-grid">
          <span className="ctl-label" id="qt-send">
            SEND ONE EVENT TO BID 1
          </span>
          <div className="btn-row" role="group" aria-labelledby="qt-send">
            <button type="button" className="btn btn-sq" onClick={() => stepEvent('trade')}>
              Market sell
            </button>
            <button type="button" className="btn btn-sq" onClick={() => stepEvent('cancel')}>
              Cancel
            </button>
            <button type="button" className="btn btn-sq" onClick={() => stepEvent('add')}>
              New order
            </button>
          </div>
          <span className="ctl-label" id="qt-model">
            CANCEL MODEL (SPEC §5)
          </span>
          <div role="group" aria-labelledby="qt-model" className="seg-group">
            {MODELS.map((m) => (
              <button
                key={m.k}
                type="button"
                className="btn btn-seg btn-sm"
                aria-pressed={model === m.k}
                onClick={() => chooseModel(m.k)}
              >
                {m.label} <span className="small">({m.note})</span>
              </button>
            ))}
          </div>
          <span className="ctl-label" id="qt-flow">
            ORDER FLOW
          </span>
          <div className="btn-row" role="group" aria-labelledby="qt-flow">
            <button
              type="button"
              className="btn btn-ghost"
              aria-pressed={!auto}
              onClick={() => {
                setAuto(!auto)
                getSim().auto = !auto
              }}
            >
              {auto ? 'Pause flow' : 'Play flow'}
            </button>
            <button type="button" className="btn btn-ghost" onClick={restart}>
              Restart
            </button>
          </div>
        </div>
        <div className="fig-note">
          <span className="strong">Illustrative simulation of price-time priority.</span> Each block is one resting
          order; height is proportional to size; the front of each queue is at the bottom. Hover a block for its place
          in line.
          <span className="swatches">
            <span>
              <i className="sw" style={{ background: lit(216, 56, 57) }} />
              bids
            </span>
            <span>
              <i className="sw" style={{ background: lit(12, 58, 57) }} />
              asks
            </span>
            <span>
              <i className="sw sw-ours" />
              our order
            </span>
          </span>
        </div>
        <div className="fig-bar">
          <ViewControls moved={orbit.moved} onReset={orbit.reset} />
        </div>
      </div>
    </div>
  )
}
