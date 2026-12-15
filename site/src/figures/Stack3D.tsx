import { useState, useSyncExternalStore } from 'react'
import { line, useCanvasFigure } from '../lib/canvas'
import { useReducedMotion } from '../lib/motion'
import { C, useTheme } from '../lib/theme'
import { PAGES, pageHref, type PageKey } from '../lib/site'

// The system, exploded: four isometric plates, one per detail page, each linked to its
// row of the list beside it. After the "technical monograph" mockup (Stack3D.dc.html).
// A diagram: the marks on the plates are symbols, not data.

const H = 516
const S = 182 // plate side
const TH = 9 // plate thickness
const GAP = 122
const TOP = 6 // y of the first plate's back corner

const LAYERS: { key: PageKey; text: string }[] = [
  { key: 'data', text: 'Binance books, replayed event by event.' },
  { key: 'engine', text: 'Price-time queues, latency and fees.' },
  { key: 'strategy', text: 'Avellaneda–Stoikov, plus one LightGBM term.' },
  { key: 'evaluation', text: 'Walk-forward days, paired bootstrap.' },
]

const cx = 176
const px = (x: number, y: number) => cx + (x - y) * 0.94
const py = (k: number, x: number, y: number) => TOP + k * GAP + (x + y) * 0.36

/** With `leaders`, dotted lines run to the right edge, where the list stands on a desktop. */
function drawStack(ctx: CanvasRenderingContext2D, W: number, t: number, active: number, leaders: boolean) {
  ctx.lineJoin = 'round'
  for (let k = LAYERS.length - 1; k >= 0; k--) {
    const on = k === active
    const ink = on ? C.bid : C.ink
    const poly = (p: [number, number, number][], fill: string, stroke: string, lw: number) => {
      ctx.beginPath()
      p.forEach(([x, y, d], i) => (i ? ctx.lineTo(px(x, y), py(k, x, y) + d) : ctx.moveTo(px(x, y), py(k, x, y) + d)))
      ctx.closePath()
      ctx.fillStyle = fill
      ctx.fill()
      ctx.strokeStyle = stroke
      ctx.lineWidth = lw
      ctx.stroke()
    }
    const seg = (x1: number, y1: number, x2: number, y2: number, c = ink, w = 1.2) => {
      ctx.beginPath()
      ctx.moveTo(px(x1, y1), py(k, x1, y1))
      ctx.lineTo(px(x2, y2), py(k, x2, y2))
      ctx.strokeStyle = c
      ctx.lineWidth = w
      ctx.stroke()
    }
    // leader to the matching row of the list
    const ly = py(k, S, 0)
    if (leaders) line(ctx, px(S, 0) + 4, ly, W, ly, on ? C.bid : C.neutral, 1, [2, 3])
    poly([[S, 0, 0], [S, S, 0], [0, S, 0], [0, S, TH], [S, S, TH], [S, 0, TH]], ink, ink, 1)
    poly([[0, 0, 0], [S, 0, 0], [S, S, 0], [0, S, 0]], on ? C.band : C.paper, ink, on ? 1.8 : 1.2)

    if (k === 0) {
      // depth bars either side of a mid
      for (let i = 0; i < 15; i++) {
        const x = 20 + i * 10.3
        const d = Math.abs(i - 7)
        if (!d) continue
        const len = 26 + 62 * Math.abs(Math.sin(i * 1.3 + t * 0.0005)) * (0.5 + 0.5 * Math.exp(-d / 6))
        seg(x, S / 2 + len / 2, x, S / 2 - len / 2, i < 7 ? C.bid : C.ask, 4)
      }
    } else if (k === 1) {
      // FIFO queues moving to the front; one of the orders is ours
      const step = (t * 0.0006) % 1
      for (let r = 0; r < 4; r++)
        for (let c = 0; c < 6; c++) {
          const x = 14 + (c + (r === 2 ? 1 - step : 0.5)) * 24
          if (x > S - 24) continue
          const y = 18 + r * 39
          const ours = r === 2 && c === 3
          poly([[x, y, 0], [x + 17, y, 0], [x + 17, y + 25, 0], [x, y + 25, 0]], ours ? C.ask : C.band, ours ? C.ask : ink, 1)
        }
    } else if (k === 2) {
      // mid, with a bid and an ask leaning around it
      const f = (x: number) => S / 2 + 26 * Math.sin(x * 0.045 + t * 0.0009) + 9 * Math.sin(x * 0.11 + t * 0.0013)
      for (let x = 12; x < S - 14; x += 4) {
        seg(x, f(x), x + 4, f(x + 4), C.ink, 1.6)
        seg(x, f(x + 9) + 30, x + 4, f(x + 13) + 30, C.bid, 1.8)
        seg(x, f(x + 9) - 30, x + 4, f(x + 13) - 30, C.ask, 1.8)
      }
    } else {
      // walk-forward folds: train, validate, test
      for (let r = 0; r < 5; r++)
        for (let c = 0; c <= r + 3; c++) {
          const x = 12 + c * 20
          const y = 16 + r * 31
          const role = c === r + 3 ? C.ask : c === r + 2 ? C.neutral : C.bid
          poly([[x, y, 0], [x + 15, y, 0], [x + 15, y + 22, 0], [x, y + 22, 0]], role, role, 0.5)
        }
    }
  }
}

const PHONE = '(max-width: 720px)'
const onPhoneChange = (cb: () => void) => {
  const m = matchMedia(PHONE)
  m.addEventListener('change', cb)
  return () => m.removeEventListener('change', cb)
}

export default function Stack3D() {
  useTheme()
  const reduced = useReducedMotion()
  const [active, setActive] = useState(-1)
  const phone = useSyncExternalStore(onPhoneChange, () => matchMedia(PHONE).matches)
  const W = phone ? 2 * cx : 500
  const { canvasRef } = useCanvasFigure({
    width: W,
    height: H,
    running: !reduced,
    initialTime: 2000,
    draw: (ctx, ms) => drawStack(ctx, W, ms, active, !phone),
  })
  return (
    <div className="stack">
      <canvas
        ref={canvasRef}
        className="stack-canvas"
        style={{ aspectRatio: `${W} / ${H}` }}
        role="img"
        aria-label="Exploded view of the system as four stacked plates: data and order book, matching engine and execution, strategy and signal, evaluation. Each layer feeds the one below it."
      />
      <ol className="stack-list" onPointerLeave={() => setActive(-1)}>
        {LAYERS.map((l, i) => {
          const p = PAGES.find((q) => q.key === l.key)!
          return (
            <li key={l.key} style={{ top: `${(100 * (py(i, S, 0) + 0)) / H}%` }}>
              <a href={pageHref(l.key)} onPointerEnter={() => setActive(i)} onFocus={() => setActive(i)} onBlur={() => setActive(-1)}>
                <b>
                  {p.n} {p.title}
                </b>
                <span>{l.text}</span>
              </a>
            </li>
          )
        })}
      </ol>
    </div>
  )
}
