import { useCallback, useRef, useState } from 'react'
import { CanvasTip } from '../components/FigureKit'
import { FONT, flowLegend, isNarrow, line, text, useCanvasFigure } from '../lib/canvas'
import type { Tip } from '../lib/orbit'
import { prefersReducedMotion, useInView, useTicker } from '../lib/motion'
import { C, tone, useTheme } from '../lib/theme'

// Port of BoostingAnimation.dc.html: gradient boosting with depth-2 trees on
// 120 synthetic points, computed in the browser. Left: data, truth and the
// stepwise ensemble; top right: the newest tree; bottom right: train vs
// held-out loss. Canvas; the round/frame state machine advances on an 80 ms
// tick (as in the mockup) only while playing and on screen, and the canvas
// repaints on each state change.

const W = 1100
const H = 460
/** Phone layout: panel A, then B (newest tree), then C (loss), stacked. */
const STACK = [
  { x: 0, y: 0, w: 600, h: 460 },
  { x: 600, y: 0, w: 500, h: 264, maxScale: 1.2 },
  { x: 600, y: 264, w: 500, h: 196, maxScale: 1.2 },
]
const R = 60

interface Tree {
  t0: number
  tl: number
  tr: number
  v: number[]
  n: number[]
}
interface Model {
  N: number
  LR: number
  SD: number
  tr: { xs: number[]; ys: number[] }
  F0: number
  trees: Tree[]
  Ftr: number[][]
  Ltr: number[]
  Lva: number[]
  truth: (x: number) => number
  bestR: number
}

const leafVal = (t: Tree, x: number) => (x <= t.t0 ? (x <= t.tl ? t.v[0] : t.v[1]) : x <= t.tr ? t.v[2] : t.v[3])
const ticksFor = (m: number) => (m <= 8 ? 14 : m <= 20 ? 7 : 4)

function build(): Model {
  const N = 120
  const LR = 0.15
  const SD = 0.35
  let seed = 20241201
  const rnd = () => {
    seed = (Math.imul(seed, 1664525) + 1013904223) >>> 0
    return seed / 4294967296
  }
  const gauss = () => {
    const u = Math.max(1e-9, rnd())
    const v = rnd()
    const z = Math.sqrt(-2 * Math.log(u)) * Math.cos(2 * Math.PI * v)
    return Math.max(-3, Math.min(3, z))
  }
  const truth = (x: number) => 0.9 * Math.tanh(2.2 * x)
  const mk = () => {
    const xs: number[] = []
    const ys: number[] = []
    for (let i = 0; i < N; i++) {
      const x = -1 + (2 * (i + 0.08 + 0.84 * rnd())) / N
      xs.push(x)
      ys.push(truth(x) + SD * gauss())
    }
    return { xs, ys }
  }
  const tr = mk()
  const va = mk()
  const mean = (a: number[]) => a.reduce((s, v) => s + v, 0) / a.length
  const F0 = mean(tr.ys)
  const best = (idx: number[], xs: number[], r: number[], minLeaf: number) => {
    const o = idx.slice().sort((a, b) => xs[a] - xs[b])
    const n = o.length
    let tot = 0
    for (const i of o) tot += r[i]
    let sl = 0
    let bg = -Infinity
    let bk = -1
    for (let k = 1; k < n; k++) {
      sl += r[o[k - 1]]
      if (k < minLeaf || n - k < minLeaf) continue
      if (xs[o[k - 1]] === xs[o[k]]) continue
      const sr = tot - sl
      const g = (sl * sl) / k + (sr * sr) / (n - k)
      if (g > bg) {
        bg = g
        bk = k
      }
    }
    const t = (xs[o[bk - 1]] + xs[o[bk]]) / 2
    return { t, L: o.slice(0, bk), Rr: o.slice(bk) }
  }
  const trees: Tree[] = []
  const Ftr = [tr.ys.map(() => F0)]
  const Fva = [va.ys.map(() => F0)]
  const mse = (F: number[], ys: number[]) => ys.reduce((s, y, i) => s + (y - F[i]) * (y - F[i]), 0) / ys.length
  const Ltr = [mse(Ftr[0], tr.ys)]
  const Lva = [mse(Fva[0], va.ys)]
  const all = tr.xs.map((_, i) => i)
  for (let m = 1; m <= R; m++) {
    const F = Ftr[m - 1]
    const r = tr.ys.map((y, i) => y - F[i])
    const s0 = best(all, tr.xs, r, 10)
    const sL = best(s0.L, tr.xs, r, 4)
    const sR = best(s0.Rr, tr.xs, r, 4)
    const groups = [sL.L, sL.Rr, sR.L, sR.Rr]
    const tree: Tree = {
      t0: s0.t,
      tl: sL.t,
      tr: sR.t,
      v: groups.map((g) => mean(g.map((i) => r[i]))),
      n: groups.map((g) => g.length),
    }
    trees.push(tree)
    Ftr.push(F.map((f, i) => f + LR * leafVal(tree, tr.xs[i])))
    Fva.push(Fva[m - 1].map((f, i) => f + LR * leafVal(tree, va.xs[i])))
    Ltr.push(mse(Ftr[m], tr.ys))
    Lva.push(mse(Fva[m], va.ys))
  }
  const bestV = Math.min(...Lva)
  return { N, LR, SD, tr, F0, trees, Ftr, Ltr, Lva, truth, bestR: Lva.indexOf(bestV) }
}

let MODEL: Model | null = null
const model = () => (MODEL ??= build())

interface State {
  m: number
  k: number
  hold: number
  playing: boolean
}

function drawBoost(ctx: CanvasRenderingContext2D, D: Model, s: State) {
  const m = Math.max(1, Math.min(R, s.m))
  const T = ticksFor(m)
  const raw = Math.min(1, s.k / T)
  const u = Math.min(1, raw / 0.7)
  const e = u * u * (3 - 2 * u)
  const op = Math.min(1, 0.25 + raw / 0.25)
  const fmt = (v: number, d: number) => (v < 0 ? '−' : '') + Math.abs(v).toFixed(d)
  const sgn = (v: number, d: number) => (v < 0 ? '−' : '+') + Math.abs(v).toFixed(d)
  const mono = FONT.mono

  ctx.fillStyle = C.paper
  ctx.fillRect(0, 0, W, H)

  // ---- panel A
  const X0 = 64
  const X1 = 560
  const YT = 70
  const YB = 392
  const YMIN = -2.2
  const YMAX = 2.6
  const sx = (x: number) => X0 + ((x + 1) / 2) * (X1 - X0)
  const sy = (y: number) => YB - ((y - YMIN) / (YMAX - YMIN)) * (YB - YT)
  const tree = D.trees[m - 1]
  text(ctx, 'A · DATA AND ENSEMBLE PREDICTION', 64, 22, { size: 12, fill: C.muted, weight: 600, ls: 0.06, short: 'A · DATA AND PREDICTION' })
  text(ctx, 'tree ' + m + ' / 60', 560, 22, { size: 13, fill: C.ink, anchor: 'end', family: mono })

  // legend
  const narrow = isNarrow()
  if (narrow) {
    const dot = (x: number, y: number) => {
      ctx.globalAlpha = 0.7
      ctx.beginPath()
      ctx.arc(x + 4, y, 3.5, 0, Math.PI * 2)
      ctx.fillStyle = C.ink2
      ctx.fill()
      ctx.globalAlpha = 1
    }
    flowLegend(
      ctx,
      [
        { w: 8, mark: dot, label: 'observation' },
        { w: 22, mark: (x, y) => line(ctx, x, y, x + 22, y, C.muted, 1.2, [4, 3]), label: 'true signal' },
        { w: 22, mark: (x, y) => line(ctx, x, y, x + 22, y, C.bid, 2), label: 'prediction' },
        { w: 2, mark: (x, y) => line(ctx, x + 1, y - 7, x + 1, y + 7, C.ask, 1.2), label: 'residual' },
        { w: 2, mark: (x, y) => line(ctx, x + 1, y - 7, x + 1, y + 7, C.ask, 1, [3, 2]), label: 'split' },
      ],
      64,
      45,
      592,
      { size: 12, fill: C.ink2 },
    )
  }
  if (!narrow) ctx.globalAlpha = 0.7
  if (!narrow) {
    ctx.beginPath()
    ctx.arc(70, 43, 2.8, 0, Math.PI * 2)
    ctx.fillStyle = C.ink2
    ctx.fill()
    ctx.globalAlpha = 1
    const lg = { size: 12, fill: C.ink2 }
    text(ctx, 'observation', 80, 47, lg)
    line(ctx, 164, 43, 186, 43, C.muted, 1.2, [4, 3])
    text(ctx, 'true signal', 192, 47, lg)
    line(ctx, 268, 43, 290, 43, C.bid, 2)
    text(ctx, 'ensemble prediction', 296, 47, lg)
    ctx.globalAlpha = 0.55
    line(ctx, 424, 37, 424, 49, C.ask, 1.2)
    ctx.globalAlpha = 1
    text(ctx, 'residual', 432, 47, lg)
    line(ctx, 492, 37, 492, 49, C.ask, 1, [3, 2])
    text(ctx, 'split', 500, 47, lg)
  }

  for (const v of [-2, -1, 0, 1, 2]) {
    line(ctx, 64, sy(v), 560, sy(v), v === 0 ? C.axis : C.grid, 1)
    text(ctx, fmt(v, 0), 56, sy(v) + 4, { size: 12, fill: C.ink3, anchor: 'end', family: mono })
  }
  for (const v of [-1, -0.5, 0, 0.5, 1]) {
    line(ctx, sx(v), 392, sx(v), 404, C.axis, 1)
    text(ctx, fmt(v, 1), sx(v), 420, { size: 12, fill: C.ink3, anchor: 'middle', family: mono })
  }
  line(ctx, 64, 392, 560, 392, C.ink, 1)
  text(ctx, 'OBI₁ = (bid₁ − ask₁) / (bid₁ + ask₁), top-of-book size imbalance', 312, 446, {
    size: 12.5,
    fill: C.ink2,
    anchor: 'middle',
    short: 'OBI₁, top-of-book size imbalance',
  })
  ctx.save()
  ctx.translate(18, 231)
  ctx.rotate(-Math.PI / 2)
  text(ctx, 'next-second mid return (bp)', 0, 0, { size: 12.5, fill: C.ink2, anchor: 'middle' })
  ctx.restore()

  // newest tree: leaf colouring strip + splits
  let vmax = 0.05
  for (const t of D.trees) for (const v of t.v) vmax = Math.max(vmax, Math.abs(v))
  const leafFill = (v: number) => {
    const k = Math.min(1, Math.abs(v) / vmax)
    return v >= 0 ? tone(216, 56, Math.round(93 - k * 21)) : tone(12, 58, Math.round(93 - k * 21))
  }
  const edgesX = [-1, tree.tl, tree.t0, tree.tr, 1]
  ctx.globalAlpha = op
  tree.v.forEach((v, i) => {
    ctx.fillStyle = leafFill(v)
    ctx.fillRect(sx(edgesX[i]), 396, sx(edgesX[i + 1]) - sx(edgesX[i]), 6)
  })
  const splitItem = (x: number, row: number, side: 'l' | 'r' | 'c') => {
    const X = sx(x)
    let anchor: 'start' | 'middle' | 'end' = 'middle'
    let tx = X
    if (side === 'l') {
      anchor = 'end'
      tx = X - 4
      if (tx - 40 < X0) {
        anchor = 'start'
        tx = X + 4
      }
    }
    if (side === 'r') {
      anchor = 'start'
      tx = X + 4
      if (tx + 40 > X1) {
        anchor = 'end'
        tx = X - 4
      }
    }
    if (side === 'c') tx = Math.max(X0 + 22, Math.min(X1 - 22, X))
    line(ctx, X, row === 1 ? 86 : 100, X, 392, C.ask, row === 1 ? 1.2 : 0.9, [3, 3])
    text(ctx, fmt(x, 2), tx, row === 1 ? 82 : 96, { size: 11, fill: C.ask, anchor, family: mono, alpha: op })
  }
  splitItem(tree.t0, 1, 'c')
  splitItem(tree.tl, 2, 'l')
  splitItem(tree.tr, 2, 'r')
  ctx.globalAlpha = 1

  // residual sticks, truth, dots, ensemble
  ctx.globalAlpha = 0.42
  ctx.strokeStyle = C.ask
  ctx.lineWidth = 1
  ctx.beginPath()
  for (let i = 0; i < D.N; i++) {
    const x = D.tr.xs[i]
    const p = D.Ftr[m - 1][i] + e * D.LR * leafVal(tree, x)
    ctx.moveTo(sx(x), sy(D.tr.ys[i]))
    ctx.lineTo(sx(x), sy(p))
  }
  ctx.stroke()
  ctx.globalAlpha = 1
  ctx.beginPath()
  for (let i = 0; i <= 80; i++) {
    const x = -1 + (2 * i) / 80
    if (i) ctx.lineTo(sx(x), sy(D.truth(x)))
    else ctx.moveTo(sx(x), sy(D.truth(x)))
  }
  ctx.strokeStyle = C.muted
  ctx.lineWidth = 1.2
  ctx.setLineDash([4, 3])
  ctx.stroke()
  ctx.setLineDash([])
  ctx.globalAlpha = 0.68
  ctx.fillStyle = C.ink2
  ctx.beginPath()
  for (let i = 0; i < D.N; i++) {
    const X = sx(D.tr.xs[i])
    const Y = sy(D.tr.ys[i])
    ctx.moveTo(X + 2.6, Y)
    ctx.arc(X, Y, 2.6, 0, Math.PI * 2)
  }
  ctx.fill()
  ctx.globalAlpha = 1

  const pred = (x: number) => {
    let f = D.F0
    for (let j = 0; j < m - 1; j++) f += D.LR * leafVal(D.trees[j], x)
    return f + e * D.LR * leafVal(tree, x)
  }
  const bs: number[] = []
  for (let j = 0; j < m; j++) {
    const t = D.trees[j]
    bs.push(t.t0, t.tl, t.tr)
  }
  bs.sort((a, b) => a - b)
  const br = [-1]
  for (const b of bs) if (b > br[br.length - 1] + 1e-12 && b < 1) br.push(b)
  br.push(1)
  ctx.beginPath()
  for (let i = 0; i < br.length - 1; i++) {
    const y = sy(pred((br[i] + br[i + 1]) / 2))
    if (i === 0) ctx.moveTo(sx(-1), y)
    else ctx.lineTo(sx(br[i]), y)
    ctx.lineTo(sx(br[i + 1]), y)
  }
  ctx.lineJoin = 'miter'
  ctx.strokeStyle = C.paper
  ctx.lineWidth = 4.5
  ctx.stroke()
  ctx.strokeStyle = C.bid
  ctx.lineWidth = 2
  ctx.stroke()

  line(ctx, 598, 12, 598, 450, C.rule, 1)

  // ---- panel B: newest tree
  text(ctx, 'B · TREE ' + m + ', FITTED TO THE RESIDUALS', 620, 22, { size: 12, fill: C.muted, weight: 600, ls: 0.06 })
  text(ctx, 'Leaf = mean residual of its points. The ensemble adds 0.15 × leaf.', 620, 42, {
    size: 12,
    fill: C.ink3,
    short: 'Leaf = mean residual; ensemble adds 0.15 × leaf.',
  })
  ctx.globalAlpha = op
  const root = { cx: 849, y: 63 }
  const kids = [
    { cx: 729, y: 133 },
    { cx: 969, y: 133 },
  ]
  const leafCx = [672, 786, 912, 1026]
  const edge = (x1: number, y1: number, x2: number, y2: number, label: string, left: boolean) => {
    line(ctx, x1, y1, x2, y2, C.neutral, 1)
    text(ctx, label, (x1 + x2) / 2 + (left ? -8 : 8), (y1 + y2) / 2 + 3, {
      size: 11,
      fill: C.muted,
      anchor: left ? 'end' : 'start',
      alpha: op,
    })
  }
  edge(root.cx, root.y + 30, kids[0].cx, kids[0].y, 'yes', true)
  edge(root.cx, root.y + 30, kids[1].cx, kids[1].y, 'no', false)
  edge(kids[0].cx, kids[0].y + 30, leafCx[0], 202, 'yes', true)
  edge(kids[0].cx, kids[0].y + 30, leafCx[1], 202, 'no', false)
  edge(kids[1].cx, kids[1].y + 30, leafCx[2], 202, 'yes', true)
  edge(kids[1].cx, kids[1].y + 30, leafCx[3], 202, 'no', false)
  const inner = [
    { cx: root.cx, y: root.y, t: tree.t0 },
    { cx: kids[0].cx, y: kids[0].y, t: tree.tl },
    { cx: kids[1].cx, y: kids[1].y, t: tree.tr },
  ]
  for (const n of inner) {
    ctx.fillStyle = C.paper
    ctx.fillRect(n.cx - 66, n.y, 132, 30)
    ctx.strokeStyle = C.ink
    ctx.lineWidth = 1
    ctx.strokeRect(n.cx - 66, n.y, 132, 30)
    text(ctx, 'OBI₁ ≤ ' + fmt(n.t, 2), n.cx, n.y + 19.5, { size: 13, fill: C.ink, anchor: 'middle', family: mono, alpha: op })
  }
  tree.v.forEach((v, i) => {
    const cx = leafCx[i]
    ctx.fillStyle = leafFill(v)
    ctx.fillRect(cx - 48, 202, 96, 42)
    ctx.strokeStyle = v >= 0 ? C.bid : C.ask
    ctx.strokeRect(cx - 48, 202, 96, 42)
    text(ctx, sgn(v, 3), cx, 220, { size: 13, fill: C.ink, anchor: 'middle', family: mono, alpha: op })
    text(ctx, 'n = ' + tree.n[i], cx, 237, { size: 11, fill: C.ink2, anchor: 'middle', family: mono, alpha: op })
  })
  ctx.globalAlpha = 1

  line(ctx, 620, 264, 1080, 264, C.rule, 1)

  // ---- panel C: loss
  const LX0 = 664
  const LX1 = 1000
  const LYT = 298
  const LYB = 392
  const lmax = Math.ceil(Math.max(D.Ltr[0], D.Lva[0]) * 10) / 10
  const lmin = Math.min(0.08, Math.min(...D.Ltr) * 0.9)
  const lx = (r: number) => LX0 + (r / R) * (LX1 - LX0)
  const ly = (v: number) => LYB - ((Math.log(v) - Math.log(lmin)) / (Math.log(lmax) - Math.log(lmin))) * (LYB - LYT)
  const curR = m - 1 + e
  const interp = (L: number[]) => L[m - 1] + e * (L[m] - L[m - 1])
  const lt = interp(D.Ltr)
  const lv = interp(D.Lva)
  text(ctx, 'C · LOSS (MSE, LOG SCALE)', 620, 284, { size: 12, fill: C.muted, weight: 600, ls: 0.06, short: 'C · LOSS (MSE)' })
  text(ctx, 'train ' + lt.toFixed(3) + ' · held-out ' + lv.toFixed(3), 1080, 284, {
    size: 11.5,
    fill: C.ink,
    anchor: 'end',
    family: mono,
  })
  for (const v of [0.1, 0.2, 0.4].filter((q) => q >= lmin && q <= lmax)) {
    line(ctx, 664, ly(v), 1000, ly(v), C.grid, 1)
    text(ctx, v.toFixed(1), 656, ly(v) + 4, { size: 11.5, fill: C.ink3, anchor: 'end', family: mono })
  }
  for (const r of [0, 10, 20, 30, 40, 50, 60]) {
    line(ctx, lx(r), 392, lx(r), 398, C.axis, 1)
    text(ctx, String(r), lx(r), 418, { size: 11.5, fill: C.ink3, anchor: 'middle', family: mono })
  }
  line(ctx, 664, 392, 1000, 392, C.ink, 1)
  const floor = D.SD * D.SD
  line(ctx, 664, ly(floor), 1000, ly(floor), C.muted, 1, [2, 3])
  text(ctx, 'noise σ²', 668, ly(floor) - 5, { size: 11, fill: C.ink3 })
  const bestV = D.Lva[D.bestR]
  ctx.beginPath()
  ctx.arc(lx(D.bestR), ly(bestV), 3, 0, Math.PI * 2)
  ctx.fillStyle = C.paper
  ctx.fill()
  ctx.strokeStyle = C.ink
  ctx.lineWidth = 1
  ctx.stroke()
  text(ctx, 'best held-out: ' + D.bestR + ' trees', lx(D.bestR) + 6, ly(bestV) - 14, { size: 11, fill: C.ink2 })

  const stroke = (pts: [number, number][], col: string, w: number) => {
    ctx.beginPath()
    pts.forEach(([x, y], i) => (i ? ctx.lineTo(x, y) : ctx.moveTo(x, y)))
    ctx.strokeStyle = col
    ctx.lineWidth = w
    ctx.lineJoin = 'miter'
    ctx.stroke()
  }
  const full = (L: number[]) => L.map((v, r) => [lx(r), ly(v)] as [number, number])
  const part = (L: number[]) => {
    const p: [number, number][] = []
    for (let r = 0; r <= m - 1; r++) p.push([lx(r), ly(L[r])])
    p.push([lx(curR), ly(interp(L))])
    return p
  }
  stroke(full(D.Lva), C.soft, 1.5)
  stroke(full(D.Ltr), tone(216, 56, 86), 1.5)
  stroke(part(D.Lva), C.muted, 1.5)
  stroke(part(D.Ltr), C.bid, 1.8)
  ctx.globalAlpha = 0.35
  line(ctx, lx(curR), 298, lx(curR), 392, C.ink, 0.6)
  ctx.globalAlpha = 1
  ctx.beginPath()
  ctx.arc(lx(curR), ly(lv), 3.5, 0, Math.PI * 2)
  ctx.fillStyle = C.paper
  ctx.fill()
  ctx.strokeStyle = C.muted
  ctx.lineWidth = 1.5
  ctx.stroke()
  ctx.beginPath()
  ctx.arc(lx(curR), ly(lt), 3.5, 0, Math.PI * 2)
  ctx.fillStyle = C.bid
  ctx.fill()
  ctx.strokeStyle = C.paper
  ctx.lineWidth = 1
  ctx.stroke()
  let tY = ly(D.Ltr[R]) + 4
  let vY = ly(D.Lva[R]) + 4
  if (Math.abs(tY - vY) < 13) {
    const mid = (tY + vY) / 2
    if (tY >= vY) {
      tY = mid + 6.5
      vY = mid - 6.5
    } else {
      tY = mid - 6.5
      vY = mid + 6.5
    }
  }
  text(ctx, 'train', 1006, tY, { size: 12, fill: C.bid, weight: 500 })
  text(ctx, 'held-out', 1006, vY, { size: 12, fill: C.ink3, weight: 500 })
  text(ctx, 'number of trees', 832, 444, { size: 12.5, fill: C.ink2, anchor: 'middle' })
}

export default function BoostingAnimation() {
  useTheme()
  const D = model()
  const [s, setS] = useState<State>(() =>
    prefersReducedMotion()
      ? { m: D.bestR || 1, k: ticksFor(D.bestR || 1), hold: 0, playing: false }
      : { m: 1, k: 0, hold: 0, playing: true },
  )
  const root = useRef<HTMLDivElement>(null)
  const inView = useInView(root)
  const onTick = useCallback((steps: number) => {
    setS((p) => {
      let q = p
      for (let i = 0; i < steps; i++) {
        const T = ticksFor(q.m)
        if (q.k < T) q = { ...q, k: q.k + 1 }
        else if (q.m < R) q = { ...q, m: q.m + 1, k: 0 }
        else if (q.hold < 40) q = { ...q, hold: q.hold + 1 }
        else q = { ...q, m: 1, k: 0, hold: 0 }
      }
      return q
    })
  }, [])
  useTicker(s.playing && inView, 80, onTick)
  const { canvasRef, toLogical, toPercent } = useCanvasFigure({
    width: W,
    height: H,
    running: false,
    draw: (ctx) => drawBoost(ctx, D, s),
    stack: { width: 600, panels: STACK },
  })
  const m = Math.max(1, Math.min(R, s.m))
  const [tip, setTip] = useState<Tip | null>(null)
  const go = (v: number) => {
    const n = Math.max(1, Math.min(R, v))
    setS({ m: n, k: ticksFor(n), hold: 0, playing: false })
  }
  // Panel C (loss) spans x 664..1000 for 0..60 trees, y 290..400.
  const roundAt = (e: React.PointerEvent<HTMLCanvasElement>) => {
    const { x, y } = toLogical(e.clientX, e.clientY)
    if (x < 650 || x > 1012 || y < 276 || y > 426) return null
    return Math.max(1, Math.min(R, Math.round(((x - 664) / 336) * R)))
  }
  const onMove = (e: React.PointerEvent<HTMLCanvasElement>) => {
    const n = roundAt(e)
    if (n === null) {
      setTip(null)
      return
    }
    if (e.buttons & 1) go(n)
    setTip({
      key: 'r' + n,
      x: 664 + (n / R) * 336,
      y: 300,
      title: n + (n === 1 ? ' tree' : ' trees'),
      lines: [
        'train MSE ' + D.Ltr[n].toFixed(3),
        'held-out MSE ' + D.Lva[n].toFixed(3),
        n === D.bestR ? 'best held-out: stop here' : n > D.bestR ? 'past the best: overfitting' : 'still improving',
      ],
    })
  }

  return (
    <div className="fig-boost" ref={root}>
      <div className="fig-stage">
        <canvas
          ref={canvasRef}
          className="fig-canvas fig-hit"
          style={{ touchAction: 'pan-y' }}
          onPointerDown={(e) => {
            const n = roundAt(e)
            if (n !== null) {
              e.currentTarget.setPointerCapture(e.pointerId)
              go(n)
            }
          }}
          onPointerMove={onMove}
          onPointerLeave={() => setTip(null)}
          role="img"
          aria-label={`Illustrative animation of gradient boosting on synthetic data. Left: 120 noisy points of next-second return against top-of-book imbalance, with a step-function prediction that improves as depth-2 trees are added. Top right: the newest tree, fitted to the current residuals. Bottom right: training and held-out squared error by number of trees. Currently ${m} of 60 trees; train error ${D.Ltr[m].toFixed(3)}, held-out error ${D.Lva[m].toFixed(3)}.`}
        />
        <CanvasTip tip={tip} width={W} height={H} toPercent={toPercent} />
      </div>
      <div className="fig-panel">
        <div className="ctl-grid">
          <span className="ctl-label" id="gb-play">
            PLAYBACK
          </span>
          <div className="btn-row" role="group" aria-labelledby="gb-play">
            <button
              type="button"
              className="btn btn-solid-outline"
              onClick={() => setS((p) => ({ ...p, playing: !p.playing, hold: p.m >= R ? 40 : p.hold }))}
            >
              {s.playing ? (
                <svg width="12" height="12" viewBox="0 0 12 12" aria-hidden="true">
                  <rect x="2" y="1.5" width="2.6" height="9" fill="currentColor" />
                  <rect x="7.4" y="1.5" width="2.6" height="9" fill="currentColor" />
                </svg>
              ) : (
                <svg width="12" height="12" viewBox="0 0 12 12" aria-hidden="true">
                  <polygon points="2.5,1.5 10.5,6 2.5,10.5" fill="currentColor" />
                </svg>
              )}
              <span>{s.playing ? 'Pause' : 'Play'}</span>
            </button>
            <button type="button" className="btn btn-sq btn-num" aria-label="Previous tree" onClick={() => go(m - 1)}>
              ◀︎
            </button>
            <button type="button" className="btn btn-sq btn-num" aria-label="Next tree" onClick={() => go(m + 1)}>
              ▶︎
            </button>
            <button type="button" className="btn btn-sq" aria-pressed={m === D.bestR} onClick={() => go(D.bestR)}>
              Best held-out ({D.bestR})
            </button>
          </div>
          <label htmlFor="gb-trees" className="ctl-label">
            TREES
          </label>
          <div className="ctl-inline">
            <input
              id="gb-trees"
              className="range"
              type="range"
              min={1}
              max={R}
              step={1}
              value={m}
              aria-valuetext={m + ' trees'}
              onChange={(ev) => {
                const v = Math.max(1, Math.min(R, Number(ev.target.value) || 1))
                setS({ m: v, k: ticksFor(v), hold: 0, playing: false })
              }}
            />
            <output htmlFor="gb-trees" className="mono gb-val">
              {m} / 60
            </output>
          </div>
        </div>
        <p className="change-line" aria-live="polite">
          <span className="k">TREE {m}</span>
          {m < D.bestR
            ? 'Both errors are still falling; the ensemble is learning the S-shape.'
            : m === D.bestR
              ? 'Held-out error is at its lowest. Early stopping would keep exactly this many trees.'
              : 'Training error keeps falling but held-out error has stopped improving: the newest trees fit noise.'}
        </p>
        <p className="fig-note">
          Click or drag on the loss chart (C) to scrub. Each tree fits what the previous trees got wrong. Illustrative
          data: 120 synthetic points, depth-2 trees, learning rate 0.15; held-out curve uses 120 fresh points from the
          same process.
        </p>
      </div>
    </div>
  )
}
