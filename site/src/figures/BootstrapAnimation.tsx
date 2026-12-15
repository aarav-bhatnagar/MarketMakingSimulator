import { useCallback, useRef, useState } from 'react'
import { FONT, fitSize, flowLegend, isNarrow, line, polyPath, text, useCanvasFigure } from '../lib/canvas'
import { prefersReducedMotion, useInView, useTicker } from '../lib/motion'
import { C, tone, useTheme } from '../lib/theme'

// Port of BootstrapAnimation.dc.html: a stationary block bootstrap of the
// Sharpe ratio on 240 synthetic, autocorrelated 1-minute PnL values (4 days x
// 60 min), 200 resamples, blocks truncated at day boundaries. About 700 marks
// per frame, so it is drawn on one canvas; the frame index advances on an
// 80 ms tick only while playing and on screen. Illustrative data.

const W = 1100
const H = 482
/** Phone layout: series and resample strip, then the dot plot, then the legend. */
const STACK = [
  { x: 0, y: 0, w: 740, h: 452 },
  { x: 740, y: 0, w: 360, h: 430, maxScale: 1.5 },
  { x: 0, y: 452, w: 740, h: 150 },
]

interface Block {
  s: number
  L: number
  dst: number
  cut: boolean
}
interface Frame {
  r: number
  b: number
  done: number
  slow: boolean
  ci?: number
}

function rng(seed: number) {
  let a = seed >>> 0
  return () => {
    a = (a + 0x6d2b79f5) >>> 0
    let t = a
    t = Math.imul(t ^ (t >>> 15), t | 1)
    t ^= t + Math.imul(t ^ (t >>> 7), t | 61)
    return ((t ^ (t >>> 14)) >>> 0) / 4294967296
  }
}
function sharpe(xs: number[]) {
  let m = 0
  for (const x of xs) m += x
  m /= xs.length
  let v = 0
  for (const x of xs) v += (x - m) * (x - m)
  v /= xs.length - 1
  return m / Math.sqrt(v)
}
function quantile(sorted: number[], q: number) {
  const h = (sorted.length - 1) * q
  const lo = Math.floor(h)
  const hi = Math.ceil(h)
  return sorted[lo] + (sorted[hi] - sorted[lo]) * (h - lo)
}

/** b values to show one block at a time: every block for short lists, strided for long ones. */
function blockSteps(nb: number, start = 1, every = 1) {
  const stride = Math.max(every, Math.ceil(nb / 24))
  const out: number[] = []
  for (let b = start; b < nb; b += stride) out.push(b)
  out.push(nb)
  return out
}

function build(meanL: number, seed: number) {
  const D = 4
  const M = 60
  const N = D * M
  const R = 200
  const P = 1 / meanL
  const r1 = rng(20241201)
  const gauss = () => {
    const u = Math.max(1e-12, r1())
    const v = r1()
    return Math.sqrt(-2 * Math.log(u)) * Math.cos(2 * Math.PI * v)
  }
  const sig = [1.0, 1.45, 0.8, 1.2]
  const phi = 0.62
  const mu = 0.22
  const pnl: number[] = []
  for (let d = 0; d < D; d++) {
    let e = 0
    for (let i = 0; i < M; i++) {
      e = phi * e + sig[d] * gauss()
      pnl.push(mu * sig[d] + e * 0.8)
    }
  }
  const obs = sharpe(pnl)
  const r2 = rng(7919 + seed * 104729)
  const res: { blocks: Block[]; sh: number }[] = []
  for (let k = 0; k < R; k++) {
    const blocks: Block[] = []
    let filled = 0
    while (filled < N) {
      const s = Math.min(N - 1, Math.floor(r2() * N))
      const dayEnd = (Math.floor(s / M) + 1) * M
      const raw = P >= 1 ? 1 : 1 + Math.floor(Math.log(Math.max(1e-12, r2())) / Math.log(1 - P))
      const L = Math.min(raw, dayEnd - s, N - filled)
      blocks.push({ s, L, dst: filled, cut: raw > dayEnd - s && L === dayEnd - s })
      filled += L
    }
    const vals = new Array<number>(N)
    for (const b of blocks) for (let j = 0; j < b.L; j++) vals[b.dst + j] = pnl[b.s + j]
    res.push({ blocks, sh: sharpe(vals) })
  }
  const sorted = res.map((r) => r.sh).sort((a, b) => a - b)
  const ciLo = quantile(sorted, 0.025)
  const ciHi = quantile(sorted, 0.975)
  let lo = Math.min(sorted[0], obs)
  let hi = Math.max(sorted[R - 1], obs)
  const pad = (hi - lo) * 0.08
  lo -= pad
  hi += pad
  const rawStep = (hi - lo) / 5
  const mag = Math.pow(10, Math.floor(Math.log10(rawStep)))
  const step = [1, 2, 2.5, 5, 10].map((m) => m * mag).find((s) => s >= rawStep)!
  const NB = 24
  const bw = (hi - lo) / NB
  const bin = res.map((r) => Math.max(0, Math.min(NB - 1, Math.floor((r.sh - lo) / bw))))
  const stackIdx: number[] = []
  const counts = new Array<number>(NB).fill(0)
  for (let k = 0; k < R; k++) {
    stackIdx.push(counts[bin[k]])
    counts[bin[k]]++
  }
  const maxCount = Math.max(...counts)
  const frames: Frame[] = []
  for (let i = 0; i < 10; i++) frames.push({ r: 0, b: 0, done: 0, slow: true })
  for (let k = 0; k < R; k++) {
    const nb = res[k].blocks.length
    if (k === 0) {
      for (const b of blockSteps(nb)) for (let t = 0; t < 3; t++) frames.push({ r: k, b, done: b === nb ? 1 : 0, slow: true })
    } else if (k === 1) {
      for (const b of blockSteps(nb)) frames.push({ r: k, b, done: b === nb ? 2 : 1, slow: true })
    } else if (k === 2) {
      for (const b of blockSteps(nb, 2, 2)) frames.push({ r: k, b, done: b === nb ? 3 : 2, slow: true })
    } else if (k < 20) {
      frames.push({ r: k, b: nb, done: k + 1, slow: false })
      frames.push({ r: k, b: nb, done: k + 1, slow: false })
    } else frames.push({ r: k, b: nb, done: k + 1, slow: false })
    if (k < 3) for (let t = 0; t < 12; t++) frames.push({ r: k, b: nb, done: k + 1, slow: true })
  }
  const ciStart = frames.length
  for (let t = 0; t < 95; t++) frames.push({ r: R - 1, b: res[R - 1].blocks.length, done: R, slow: false, ci: t })
  return {
    meanL, D, M, N, R, pnl, obs, res, ciLo, ciHi, lo, hi, step, NB, bw, bin, stackIdx, maxCount, frames, ciStart,
    amp: 44 / Math.max(...pnl.map(Math.abs)),
  }
}
type Sim = ReturnType<typeof build>
const SIMS = new Map<string, Sim>()
const sim = (meanL: number, seed: number) => {
  const k = meanL + ':' + seed
  let s = SIMS.get(k)
  if (!s) {
    s = build(meanL, seed)
    SIMS.set(k, s)
  }
  return s
}
const BLOCKS = [1, 2, 5, 10, 20, 40]

const f3 = (v: number) => (v < 0 ? '−' : '') + Math.abs(v).toFixed(3)

function frameInfo(S: Sim, f: number) {
  const fr = S.frames[Math.max(0, Math.min(S.frames.length - 1, f))]
  const res = S.res[fr.r]
  const blocks = res.blocks.slice(0, fr.b)
  const curB = fr.slow && fr.b > 0 && !(fr.done > fr.r) ? blocks[blocks.length - 1] : null
  const lastB = fr.slow && fr.b > 0 ? blocks[blocks.length - 1] : null
  const showB = curB || (lastB && fr.done === fr.r + 1 && fr.r < 3 ? lastB : null)
  return { fr, res, blocks, showB }
}

function drawBoot(ctx: CanvasRenderingContext2D, S: Sim, f: number) {
  const { fr, res, blocks, showB } = frameInfo(S, f)
  const mono = FONT.mono
  const X0 = 40
  const X1 = 720
  const GAP = 14
  const pitchT = (X1 - X0 - GAP * (S.D - 1)) / S.N
  const pitchB = (X1 - X0) / S.N
  const xT = (i: number) => X0 + i * pitchT + Math.floor(i / S.M) * GAP
  const xB = (i: number) => X0 + i * pitchB
  const bwT = pitchT * 0.72
  const bwB = pitchB * 0.72
  const zT = 135
  const zB = 325
  const posF = tone(216, 56, 56)
  const negF = C.neutralD
  const bar = (x: number, w: number, z: number, v: number, hi: boolean) => {
    const h = Math.max(0.6, Math.abs(v) * S.amp)
    ctx.fillStyle = hi ? (v >= 0 ? C.bid : C.ink3) : v >= 0 ? posF : negF
    ctx.fillRect(x, v >= 0 ? z - h : z, w, h)
  }

  const narrow = isNarrow()
  ctx.fillStyle = C.paper
  ctx.fillRect(0, 0, W, narrow ? H + 140 : H)
  text(ctx, 'STATIONARY BLOCK BOOTSTRAP OF THE SHARPE RATIO', 40, 26, {
    size: 12.5,
    fill: C.muted,
    weight: 600,
    ls: 0.06,
    short: 'BLOCK BOOTSTRAP OF THE SHARPE RATIO',
  })
  if (narrow) text(ctx, 'resamples: ' + fr.done + ' / 200', 780, 26, { size: 13, fill: C.ink, family: mono })
  else
    text(ctx, 'resamples: ' + fr.done + ' of 200 shown (real analysis: 10,000)', 1060, 26, {
      size: 13,
      fill: C.ink,
      family: mono,
      anchor: 'end',
    })
  line(ctx, 40, 38, 1060, 38, C.rule, 1)
  text(ctx, 'OBSERVED · 1-MINUTE NET PNL · 4 TEST DAYS', 40, narrow ? 57 : 60, { size: 12, fill: C.muted, ls: 0.06, short: 'OBSERVED · 1-MIN NET PNL' })
  for (let d = 0; d < 4; d++)
    text(ctx, 'TEST DAY ' + (d + 1), xT(d * S.M), narrow ? 83 : 80, { size: 11, fill: C.muted, family: mono, short: 'DAY ' + (d + 1) })

  let sx0 = 0
  let sx1 = 0
  if (showB) {
    sx0 = xT(showB.s) - 1
    sx1 = xT(showB.s + showB.L - 1) + bwT + 1
    ctx.fillStyle = tone(12, 58, 93)
    ctx.fillRect(sx0, 86, sx1 - sx0, 98)
  }
  line(ctx, 40, zT, 720, zT, C.axis, 0.75)
  text(ctx, '0', 33, zT + 4, { size: 11, fill: C.muted, family: mono, anchor: 'end' })
  S.pnl.forEach((v, i) => bar(xT(i), bwT, zT, v, !!showB && i >= showB.s && i < showB.s + showB.L))
  for (const d of [1, 2, 3]) {
    const x = xT(d * S.M) - GAP / 2 - (pitchT - bwT) / 2
    line(ctx, x, 70, x, 192, C.ink, 0.75, [2, 3])
  }
  ctx.globalAlpha = 0.32
  ctx.fillStyle = C.ask
  for (const b of blocks) if (b !== showB) ctx.fillRect(xT(b.s), 187, xT(b.s + b.L - 1) + bwT - xT(b.s), 3)
  ctx.globalAlpha = 1

  let status = 'Blocks are drawn with replacement and copied left to right.'
  if (showB) {
    const dx0 = xB(showB.dst) - 1
    const dx1 = xB(showB.dst + showB.L - 1) + bwB + 1
    line(ctx, sx0, 187, sx1, 187, C.ask, 1.5)
    polyPath(ctx, [sx0, 190, sx1, 190, dx1, 276, dx0, 276])
    ctx.globalAlpha = 0.07
    ctx.fillStyle = C.ask
    ctx.fill()
    ctx.globalAlpha = 0.7
    ctx.strokeStyle = C.ask
    ctx.lineWidth = 0.75
    ctx.stroke()
    ctx.globalAlpha = 1
    if (showB.cut) {
      const right = sx1 + 4 + 110 > X1
      text(ctx, 'cut at day boundary', right ? sx1 - 2 : sx1 + 4, narrow ? 210 : 203, {
        size: 11,
        fill: C.ask,
        anchor: right ? 'end' : 'start',
        short: 'cut at day end',
      })
    }
    const day = Math.floor(showB.s / S.M) + 1
    const m0 = (showB.s % S.M) + 1
    const m1 = m0 + showB.L - 1
    status = `block ${blocks.length}: day ${day}, min ${m0}${showB.L > 1 ? '–' + m1 : ''} (${showB.L} min${showB.cut ? ', cut at day end' : ''})`
  } else if (fr.b > 0 && fr.done > fr.r) {
    status = res.blocks.length + ' blocks, mean length ' + (S.N / res.blocks.length).toFixed(1) + ' min'
  }

  // resample strip
  blocks.forEach((b, j) => {
    ctx.fillStyle = showB === b ? tone(12, 58, 93) : j % 2 ? C.band : C.paper
    ctx.fillRect(xB(b.dst) - pitchB * 0.14, 278, b.L * pitchB, 94)
  })
  line(ctx, 40, zB, 720, zB, C.axis, 0.75, blocks.length ? null : [2, 3])
  text(ctx, '0', 33, zB + 4, { size: 11, fill: C.muted, family: mono, anchor: 'end' })
  const map = new Int32Array(S.N).fill(-1)
  for (const b of blocks) for (let j = 0; j < b.L; j++) map[b.dst + j] = b.s + j
  for (let i = 0; i < S.N; i++)
    if (map[i] >= 0) bar(xB(i), bwB, zB, S.pnl[map[i]], !!showB && i >= showB.dst && i < showB.dst + showB.L)
  text(ctx, 'RESAMPLE ' + (fr.r + 1) + ' · 240 MIN · BLOCKS COPIED LEFT TO RIGHT', 40, 394, {
    size: 12,
    fill: C.muted,
    ls: 0.06,
    short: 'RESAMPLE ' + (fr.r + 1) + ' · 240 MIN',
  })
  text(ctx, status, 40, narrow ? 420 : 414, { size: 12, fill: C.ink2, family: mono })
  if (fr.done > fr.r && fr.b > 0)
    text(ctx, 'Sharpe of this resample: ' + f3(res.sh), narrow ? 40 : 720, narrow ? 446 : 414, {
      size: 12,
      fill: C.ink,
      family: mono,
      anchor: narrow ? 'start' : 'end',
    })

  // histogram (dot plot)
  const HX0 = 780
  const HX1 = 1060
  const base = 370
  const sx = (v: number) => HX0 + ((v - S.lo) / (S.hi - S.lo)) * (HX1 - HX0)
  const binPx = (HX1 - HX0) / S.NB
  const dy = Math.min(binPx, 240 / S.maxCount)
  const rad = Math.max(1.5, Math.min(binPx, dy) / 2 - 0.7)
  const ci = fr.ci !== undefined
  text(ctx, 'RESAMPLED SHARPE RATIOS', 780, 60, { size: 12, fill: C.muted, ls: 0.06 })
  for (let k = 0; k < fr.done; k++) {
    const sh = S.res[k].sh
    const inside = sh >= S.ciLo && sh <= S.ciHi
    ctx.beginPath()
    ctx.arc(HX0 + (S.bin[k] + 0.5) * binPx, base - (S.stackIdx[k] + 0.5) * dy, rad, 0, Math.PI * 2)
    ctx.fillStyle = k === fr.done - 1 && !ci ? C.ask : ci && !inside ? C.neutralL : tone(216, 56, 56)
    ctx.fill()
  }
  line(ctx, 780, 376, 1060, 376, C.ink, 1)
  const dec = Math.min(3, (String(S.step).split('.')[1] || '').length)
  for (let v = Math.ceil(S.lo / S.step) * S.step; v <= S.hi + 1e-9; v += S.step) {
    const t = Math.abs(v) < 1e-9 ? '0' : (v < 0 ? '−' : '') + Math.abs(v).toFixed(dec)
    line(ctx, sx(v), 376, sx(v), 381, C.ink, 1)
    text(ctx, t, sx(v), 395, { size: 11, fill: C.ink3, family: mono, anchor: 'middle' })
  }
  text(ctx, 'mean ÷ sd of 1-min PnL (not annualised)', 920, 414, {
    size: 11.5,
    fill: C.muted,
    anchor: 'middle',
    short: 'mean ÷ sd, 1-min PnL',
  })
  const ox = sx(S.obs)
  const otxt = 'observed ' + f3(S.obs)
  const ow = otxt.length * 6.7 * (fitSize(11) / 11)
  line(ctx, ox, 112, ox, 376, C.ink, 1)
  text(ctx, otxt, Math.max(HX0 + ow / 2, Math.min(HX1 - ow / 2, ox)), 106, {
    size: 11,
    fill: C.ink,
    family: mono,
    anchor: 'middle',
  })
  if (ci) {
    const ciT = '95% CI [' + f3(S.ciLo) + ', ' + f3(S.ciHi) + ']'
    const cw = ciT.length * 7 * (fitSize(11.5) / 11.5)
    const x1 = sx(S.ciLo)
    const x2 = sx(S.ciHi)
    ctx.globalAlpha = Math.min(1, (fr.ci! + 1) / 10)
    line(ctx, x1, 88, x1, 376, C.ask, 1.25, [4, 3])
    line(ctx, x2, 88, x2, 376, C.ask, 1.25, [4, 3])
    line(ctx, x1, 88, x2, 88, C.ask, 1.25)
    text(ctx, ciT, Math.max(HX0 + cw / 2, Math.min(HX1 - cw / 2, (x1 + x2) / 2)), 80, {
      size: 11.5,
      fill: C.ask,
      family: mono,
      anchor: 'middle',
    })
    ctx.globalAlpha = 1
  }

  // legend
  if (narrow) {
    const sq = (col: string, w = 8) => (x: number, y: number) => {
      ctx.fillStyle = col
      ctx.fillRect(x, y - 6, w, 12)
    }
    const yEnd = flowLegend(
      ctx,
      [
        { w: 8, mark: sq(tone(216, 56, 56)), label: 'gain minute' },
        { w: 8, mark: sq(C.neutralD), label: 'loss minute' },
        {
          w: 14,
          mark: (x, y) => {
            sq(tone(12, 58, 93), 14)(x, y)
            ctx.strokeStyle = C.ask
            ctx.lineWidth = 0.75
            ctx.strokeRect(x, y - 6, 14, 12)
          },
          label: 'block copied (mean ' + S.meanL + ' min)',
        },
        { w: 2, mark: (x, y) => line(ctx, x + 1, y - 8, x + 1, y + 8, C.ink, 0.75, [2, 3]), label: 'day boundary' },
        { w: 2, mark: (x, y) => line(ctx, x + 1, y - 8, x + 1, y + 8, C.ink, 1), label: 'observed Sharpe' },
        { w: 2, mark: (x, y) => line(ctx, x + 1, y - 8, x + 1, y + 8, C.ask, 1.25, [4, 3]), label: '2.5th / 97.5th pct' },
      ],
      40,
      480,
      720,
      { size: 12, fill: C.ink2 },
    )
    text(ctx, 'Illustrative synthetic data (real run: 10,000 resamples)', 40, yEnd + fitSize(12) * 1.6, { size: 12, fill: C.ink3 })
    return
  }
  line(ctx, 40, 430, 1060, 430, C.rule, 1)
  const lg = { size: 12, fill: C.ink2 }
  ctx.fillStyle = tone(216, 56, 56)
  ctx.fillRect(40, 441, 8, 10)
  text(ctx, 'gain minute', 54, 450, lg)
  ctx.fillStyle = C.neutralD
  ctx.fillRect(136, 441, 8, 10)
  text(ctx, 'loss minute', 150, 450, lg)
  ctx.fillStyle = tone(12, 58, 93)
  ctx.fillRect(228, 441, 14, 10)
  ctx.strokeStyle = C.ask
  ctx.lineWidth = 0.75
  ctx.strokeRect(228, 441, 14, 10)
  text(ctx, 'block being copied (geometric length, mean ' + S.meanL + ' min here)', 248, 450, lg)
  line(ctx, 604, 440, 604, 452, C.ink, 0.75, [2, 3])
  text(ctx, 'day boundary', 612, 450, lg)
  line(ctx, 708, 440, 708, 452, C.ink, 1)
  text(ctx, 'observed Sharpe', 716, 450, lg)
  line(ctx, 828, 440, 828, 452, C.ask, 1.25, [4, 3])
  text(ctx, '2.5th / 97.5th percentile', 836, 450, lg)
  text(
    ctx,
    'Illustrative data; the real analysis uses 10,000 resamples and paired indices for ΔSharpe. Days are shortened to 60 synthetic minutes here.',
    40,
    473,
    { size: 12, fill: C.ink3 },
  )
}

export default function BootstrapAnimation() {
  useTheme()
  const [li, setLi] = useState(3) // mean block length 10 min
  const [seed, setSeed] = useState(0)
  const S = sim(BLOCKS[li], seed)
  const iid = sim(1, seed)
  const [st, setSt] = useState(() =>
    prefersReducedMotion() ? { f: S.ciStart + 20, playing: false } : { f: 0, playing: true },
  )
  const root = useRef<HTMLDivElement>(null)
  const inView = useInView(root)
  const nFrames = S.frames.length
  const onTick = useCallback((n: number) => setSt((p) => ({ ...p, f: p.f + n })), [setSt])
  useTicker(st.playing && inView, 80, onTick)
  const f = st.f % nFrames
  const { canvasRef } = useCanvasFigure({
    width: W,
    height: H,
    running: false,
    draw: (ctx) => drawBoot(ctx, S, f),
    stack: { width: 740, panels: STACK },
  })
  const fr = S.frames[f]
  const phaseText =
    fr.ci !== undefined
      ? '95% interval = 2.5th to 97.5th percentile of the resampled Sharpe ratios.'
      : fr.slow
        ? 'Slow motion: one block at a time.'
        : 'Fast forward: one full resample per step.'
  const paused = !st.playing
  // Changing the block length or the random draws jumps straight to the finished interval to compare widths.
  const showCi = (nextS: Sim) => setSt({ f: nextS.ciStart + 12, playing: false })
  const w = S.ciHi - S.ciLo
  const wIid = iid.ciHi - iid.ciLo
  return (
    <div className="fig-boot" ref={root}>
      <div className="fig-stage">
        <canvas
          ref={canvasRef}
          className="fig-canvas"
          role="img"
          aria-label={`Animated illustration of the stationary block bootstrap on illustrative data. Top: a synthetic, autocorrelated 1-minute PnL series over four test days separated by day boundaries. Random blocks of geometric length (mean ${S.meanL} minutes), never crossing a day boundary, are highlighted and copied in order into a resample strip below. Each finished resample adds one dot to a histogram of resampled Sharpe ratios on the right; after 200 resamples the 2.5th and 97.5th percentiles are marked as a 95 percent confidence interval from ${f3(S.ciLo)} to ${f3(S.ciHi)}.`}
        />
      </div>
      <div className="fig-panel">
        <div className="ctl-grid">
          <label htmlFor="boot-L" className="ctl-label">
            MEAN BLOCK LENGTH
          </label>
          <div className="ctl-inline">
            <input
              id="boot-L"
              className="range"
              type="range"
              min={0}
              max={BLOCKS.length - 1}
              step={1}
              value={li}
              aria-valuetext={BLOCKS[li] + ' minutes'}
              onChange={(e) => {
                const n = Number(e.target.value)
                setLi(n)
                showCi(sim(BLOCKS[n], seed))
              }}
            />
            <output htmlFor="boot-L" className="mono gb-val">
              {BLOCKS[li]} min
            </output>
            <button
              type="button"
              className="btn btn-sq"
              onClick={() => {
                setSeed(seed + 1)
                showCi(sim(BLOCKS[li], seed + 1))
              }}
            >
              New random resamples
            </button>
          </div>
          <span className="ctl-label" id="boot-play">
            PLAYBACK
          </span>
          <div className="btn-row" role="group" aria-labelledby="boot-play">
            <button
              type="button"
              className={paused ? 'btn btn-solid' : 'btn btn-ghost'}
              onClick={() => setSt((p) => ({ ...p, playing: !p.playing }))}
            >
              {paused ? 'Play' : 'Pause'}
            </button>
            <button
              type="button"
              className="btn btn-ghost"
              aria-label="Step one frame"
              onClick={() => setSt((p) => ({ f: (p.f % nFrames) + 1, playing: false }))}
            >
              Step ▸
            </button>
            <button type="button" className="btn btn-ghost" onClick={() => setSt({ f: 0, playing: true })}>
              Restart
            </button>
            <button type="button" className="btn btn-ghost" onClick={() => setSt((p) => ({ ...p, f: S.ciStart + 10 }))}>
              Skip to interval
            </button>
          </div>
        </div>
        <p className="change-line" aria-live="polite">
          <span className="k">INTERVAL WIDTH</span>
          {BLOCKS[li] === 1
            ? `With blocks of 1 minute every minute is drawn independently: width ${f3(w)}. That ignores the autocorrelation, so the interval is too narrow. Try 10 minutes.`
            : `Mean block ${BLOCKS[li]} min: width ${f3(w)}, against ${f3(wIid)} if minutes were treated as independent (${(w / wIid).toFixed(2)}×). Autocorrelated PnL carries less information than it seems, so honest intervals are wider.`}
        </p>
        <p className="fig-note" aria-live="polite">
          {phaseText}
        </p>
      </div>
    </div>
  )
}
