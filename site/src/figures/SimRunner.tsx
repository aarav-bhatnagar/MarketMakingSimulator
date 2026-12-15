import { useEffect, useRef, useState } from 'react'
import { CanvasTip } from '../components/FigureKit'
import { FONT, line, text, useCanvasFigure, useElementWidth } from '../lib/canvas'
import { C, useTheme } from '../lib/theme'
import type { Tip } from '../lib/orbit'
import {
  CANCEL_MODELS, FILL, FILL_COLS, TRACE, TRACE_COLS, type FromWorker, type SimParams, type SimResult, type SimSummary, type DemoManifest, type ToWorker,
} from '../sim/types'

// The browser simulator (SPEC §10 C): controls, a Web Worker run of the C++ engine, and the
// result drawn on one canvas. Three panels share the x-axis rules: the top panel shows a
// time window of mid, quotes and fills; inventory and PnL below always show the whole run.

const GAMMAS = [1e-5, 2e-5, 5e-5, 1e-4, 2e-4, 5e-4, 1e-3, 2e-3, 5e-3, 1e-2, 2e-2, 5e-2, 0.1]
const LATENCIES_MS = [0, 1, 2, 5, 10, 20, 50, 100, 200, 500]
const NOTIONALS = [250, 500, 1000, 2000, 5000, 10000, 20000]
const SPANS = [
  { s: 10, label: '10 s' },
  { s: 60, label: '1 min' },
  { s: 180, label: '3 min' },
  { s: 0, label: 'All' },
]
const CANCELS = [
  { v: CANCEL_MODELS.uniform, label: 'Uniform' },
  { v: CANCEL_MODELS.front, label: 'Front' },
  { v: CANCEL_MODELS.back, label: 'Back' },
]
const DEFAULTS: Omit<SimParams, 'warmup_min'> = {
  gamma: 1e-3,
  latency_us: 5000,
  maker_bps: 2,
  order_notional: 1000,
  q_max_units: 5,
  cancel_model: CANCEL_MODELS.uniform,
  alpha: 0,
}

const MINUS = '−'
const num = (v: number, d: number) =>
  (v < 0 && Number(v.toFixed(d)) !== 0 ? MINUS : '') +
  Math.abs(v).toLocaleString('en-US', { minimumFractionDigits: d, maximumFractionDigits: d })
const clock = (us: number, ms = false) => new Date(us / 1000).toISOString().slice(11, ms ? 21 : 19)
const lastRow = (r: SimResult) => r.trace.length / TRACE_COLS - 1

/** Round step (1, 2, 5 x 10^n) giving about n ticks over a span. */
function niceStep(span: number, n: number) {
  const raw = span / n
  const p = 10 ** Math.floor(Math.log10(raw))
  const m = raw / p
  return (m > 5 ? 10 : m > 2 ? 5 : m > 1 ? 2 : 1) * p
}

const TIME_STEPS = [1, 2, 5, 10, 15, 30, 60, 120, 300]

function extent(a: Float64Array, col: number, i0: number, i1: number, init: [number, number]): [number, number] {
  let [lo, hi] = init
  for (let i = i0; i <= i1; i++) {
    const v = a[i * TRACE_COLS + col]
    if (v < lo) lo = v
    if (v > hi) hi = v
  }
  return [lo, hi]
}

function Chart({ result, manifest }: { result: SimResult; manifest: DemoManifest }) {
  const box = useRef<HTMLDivElement>(null)
  const w = useElementWidth(box)
  // The view lives here so that it survives a re-run and a resize.
  const [view, setView] = useState<View>({ span: 60, start: 0 })
  return <div ref={box}>{w > 0 && <ChartCanvas result={result} manifest={manifest} width={w} view={view} setView={setView} />}</div>
}

/** Window of the top panel: length (0 = whole run) and start, in seconds after quoting starts. */
interface View {
  span: number
  start: number
}

const PRICE_H = 222
const SMALL_H = 58
const GAP_H = 32
const GAP1 = 50 // room for the time labels of the top panel
const TOP = 20
const HEIGHT = TOP + PRICE_H + GAP1 + GAP_H + 2 * SMALL_H + 22

function ChartCanvas({ result, manifest, width, view, setView }: {
  result: SimResult
  manifest: DemoManifest
  width: number
  view: View
  setView: (v: View) => void
}) {
  const { span, start } = view
  const setStart = (s: number) => setView({ span, start: s })
  const [hover, setHover] = useState<number | null>(null)
  const { trace, fills } = result
  const n = lastRow(result)
  const at = (i: number, col: number) => trace[i * TRACE_COLS + col]
  const t0 = at(0, TRACE.ts_us)
  const tEnd = at(n, TRACE.ts_us)
  const total = (tEnd - t0) / 1e6
  const spanS = span || total
  const s0 = Math.max(0, Math.min(start, total - spanS))
  const tick = manifest.tick_size
  const lot = manifest.lot_size
  const perRow = (tEnd - t0) / n

  const X0 = width < 520 ? 62 : 76
  const X1 = width - 12
  const y2 = TOP + PRICE_H + GAP1
  const y3 = y2 + SMALL_H + GAP_H
  const i0 = Math.max(0, Math.floor((s0 * 1e6) / perRow))
  const i1 = Math.min(n, Math.ceil(((s0 + spanS) * 1e6) / perRow))
  const wx = (t: number) => X0 + ((t - t0) / 1e6 - s0) * ((X1 - X0) / spanS)
  const ox = (t: number) => X0 + ((t - t0) / (tEnd - t0)) * (X1 - X0)

  const draw = (ctx: CanvasRenderingContext2D) => {
    const label = (s: string, x: number, y: number, anchor: 'start' | 'middle' | 'end' = 'end') =>
      text(ctx, s, x, y, { size: 11.5, fill: C.muted, family: FONT.mono, anchor })
    const axis = (y: number, h: number, lo: number, hi: number, fmt: (v: number) => string, ticks: number) => {
      const sy = (v: number) => y + h - ((v - lo) / (hi - lo)) * h
      const step = niceStep(hi - lo, ticks)
      for (let v = Math.ceil(lo / step) * step; v <= hi + 1e-9; v += step) {
        line(ctx, X0, sy(v), X1, sy(v), Math.abs(v) < step / 1e6 ? C.axis : C.grid)
        label(fmt(v), X0 - 8, sy(v) + 4)
      }
      return sy
    }
    const timeAxis = (y: number, from: number, secs: number, x: (t: number) => number) => {
      const step = (TIME_STEPS.find((s) => (secs / s) * 74 < X1 - X0) ?? 300) * 1e6
      for (let t = Math.ceil(from / step) * step; t <= from + secs * 1e6; t += step) {
        line(ctx, x(t), y, x(t), y + 4, C.axis)
        if (x(t) > X0 + 24 && x(t) < X1 - 24) label(clock(t), x(t), y + 17, 'middle')
      }
      line(ctx, X0, y, X1, y, C.axis)
    }
    const title = (s: string, y: number) => text(ctx, s, 0, y, { size: 12.5, fill: C.ink2, weight: 600 })
    const path = (col: number, a: number, b: number, x: (t: number) => number, sy: (v: number) => number, stroke: string, lw: number, steps: boolean) => {
      ctx.beginPath()
      let prev = NaN
      for (let i = a; i <= b; i++) {
        const v = at(i, col)
        if (Number.isNaN(v)) {
          prev = NaN
          continue
        }
        const px = x(at(i, TRACE.ts_us))
        if (Number.isNaN(prev)) ctx.moveTo(px, sy(v))
        else {
          if (steps && v !== prev) ctx.lineTo(px, sy(prev))
          ctx.lineTo(px, sy(v))
        }
        prev = v
      }
      ctx.strokeStyle = stroke
      ctx.lineWidth = lw
      ctx.lineJoin = 'round'
      ctx.stroke()
    }

    // price window
    title('Synthetic price, our quotes and fills', 11)
    let e: [number, number] = [Infinity, -Infinity]
    for (const col of [TRACE.mid_ticks, TRACE.bid_ticks, TRACE.ask_ticks]) e = extent(trace, col, i0, i1, e)
    const pad = Math.max(2, (e[1] - e[0]) * 0.06)
    const decimals = niceStep((e[1] - e[0] + 2 * pad) * tick, 5) < 1 ? 1 : 0
    const sy = axis(TOP, PRICE_H, (e[0] - pad) * tick, (e[1] + pad) * tick, (v) => v.toFixed(decimals), 5)
    const py = (v: number) => sy(v * tick)
    ctx.save()
    ctx.beginPath()
    ctx.rect(X0, TOP, X1 - X0, PRICE_H)
    ctx.clip()
    const thin = spanS > 200
    path(TRACE.bid_ticks, i0, i1, wx, py, C.bid, thin ? 1 : 1.5, true)
    path(TRACE.ask_ticks, i0, i1, wx, py, C.ask, thin ? 1 : 1.5, true)
    path(TRACE.mid_ticks, i0, i1, wx, py, C.ink, thin ? 1 : 1.5, false)
    const r = thin ? 3.5 : 5.5
    for (let i = 0; i < fills.length; i += FILL_COLS) {
      const x = wx(fills[i + FILL.local_ts_us])
      if (x < X0 - r || x > X1 + r || fills[i + FILL.source] === 4) continue
      const buy = fills[i + FILL.side] === 0
      const y = py(fills[i + FILL.px_ticks])
      const d = buy ? -r : r // apex up for a buy, down for a sell
      ctx.beginPath()
      ctx.moveTo(x, y + d)
      ctx.lineTo(x - r, y - d * 0.8)
      ctx.lineTo(x + r, y - d * 0.8)
      ctx.closePath()
      ctx.lineWidth = thin ? 2 : 3
      ctx.strokeStyle = C.paper
      ctx.stroke()
      ctx.fillStyle = buy ? C.bid : C.ask
      ctx.fill()
    }
    ctx.restore()
    timeAxis(TOP + PRICE_H, t0 + s0 * 1e6, spanS, wx)

    // whole-run panels, with the window above marked
    const small = (y: number, name: string, col: number, k: number, fmt: (v: number) => string, stepped: boolean) => {
      title(name, y - 10)
      if (span) {
        ctx.fillStyle = C.soft
        ctx.fillRect(ox(t0 + s0 * 1e6), y, ox(t0 + (s0 + spanS) * 1e6) - ox(t0 + s0 * 1e6), SMALL_H)
      }
      const [lo, hi] = extent(trace, col, 0, n, [0, 0])
      const m = Math.max((hi - lo) * 0.08, 1e-9 + (hi === lo ? 1 : 0))
      const s = axis(y, SMALL_H, (lo - m) * k, (hi + m) * k, fmt, 3)
      path(col, 0, n, ox, (v) => s(v * k), C.ink, 1.5, stepped)
      if (span)
        for (const b of [s0, s0 + spanS]) line(ctx, ox(t0 + b * 1e6), y, ox(t0 + b * 1e6), y + SMALL_H, C.neutral)
    }
    small(y2, 'Inventory, whole run', TRACE.position_lots, lot, (v) => num(v, 3), true)
    small(y3, 'Net PnL, whole run', TRACE.equity, 1, (v) => num(v, 0), false)
    timeAxis(y3 + SMALL_H, t0, total, ox)

    if (hover !== null) {
      const t = at(hover, TRACE.ts_us)
      if (hover >= i0 && hover <= i1) line(ctx, wx(t), TOP, wx(t), TOP + PRICE_H, C.muted)
      line(ctx, ox(t), y2, ox(t), y2 + SMALL_H, C.muted)
      line(ctx, ox(t), y3, ox(t), y3 + SMALL_H, C.muted)
    }
  }

  const { canvasRef, toLogical } = useCanvasFigure({ width, height: HEIGHT, running: false, draw })

  /** Seconds after t0 under the pointer, and whether it is in the top panel. */
  const locate = (cx: number, cy: number) => {
    const p = toLogical(cx, cy)
    const f = Math.max(0, Math.min(1, (p.x - X0) / (X1 - X0)))
    const top = p.y < y2 - GAP1 / 2
    return { sec: top ? s0 + f * spanS : f * total, top }
  }
  const moveTo = (sec: number) => setStart(Math.round(Math.max(0, Math.min(total - spanS, sec - spanS / 2))))

  let tip: Tip | null = null
  if (hover !== null) {
    const t = at(hover, TRACE.ts_us)
    const q = (v: number) => (Number.isNaN(v) ? 'no quote' : (v * tick).toFixed(1))
    const inWindow = hover >= i0 && hover <= i1
    tip = {
      key: String(hover),
      x: inWindow ? wx(t) : ox(t),
      y: inWindow ? TOP + PRICE_H * 0.55 : y2,
      title: clock(t, true),
      lines: [
        `mid ${(at(hover, TRACE.mid_ticks) * tick).toFixed(2)}`,
        `bid ${q(at(hover, TRACE.bid_ticks))}`,
        `ask ${q(at(hover, TRACE.ask_ticks))}`,
        `inventory ${num(at(hover, TRACE.position_lots) * lot, 3)} units`,
        `PnL ${num(at(hover, TRACE.equity), 2)}`,
      ],
    }
  }
  const s = result.summary
  return (
    <div className="sim-chart">
      <div className="sim-canvas">
        <canvas
          ref={canvasRef}
          style={{ width: '100%', aspectRatio: `${width} / ${HEIGHT}`, display: 'block', touchAction: 'pan-y' }}
          role="img"
          aria-label={`Mid, quotes and fills in a movable window, with inventory and PnL over the whole run. ${s.fills} fills, net PnL ${num(s.pnl_net, 2)}, largest inventory ${num(s.max_abs_q_lots * lot, 3)} units.`}
          onPointerMove={(ev) => {
            const { sec, top } = locate(ev.clientX, ev.clientY)
            setHover(Math.max(0, Math.min(n, Math.round((sec * 1e6) / perRow))))
            if (ev.buttons && !top) moveTo(sec)
          }}
          onPointerDown={(ev) => {
            const { sec, top } = locate(ev.clientX, ev.clientY)
            if (!top) moveTo(sec)
          }}
          onPointerLeave={() => setHover(null)}
        />
        <CanvasTip tip={tip} width={width} height={HEIGHT} />
      </div>
      <div className="sim-window">
        <div className="seg-group" role="group" aria-label="Length of the top panel">
          {SPANS.map((o) => (
            <button key={o.label} type="button" className="btn btn-seg" aria-pressed={span === o.s} onClick={() => setView({ span: o.s, start })}>
              {o.label}
            </button>
          ))}
        </div>
        <input
          className="range"
          type="range"
          min={0}
          max={Math.max(0, Math.floor(total - spanS))}
          step={1}
          value={Math.floor(s0)}
          disabled={!span}
          aria-label="Start of the top panel"
          aria-valuetext={clock(t0 + s0 * 1e6)}
          onChange={(ev) => setStart(Number(ev.target.value))}
        />
        <div className="fig-legend" aria-hidden="true">
          <span><i className="sim-key" style={{ background: C.bid }} />our bid</span>
          <span><i className="sim-key" style={{ background: C.ask }} />our ask</span>
          <span><svg width="11" height="10"><path d="M5.5 0 11 10H0z" fill={C.bid} /></svg>bought</span>
          <span><svg width="11" height="10"><path d="M5.5 10 11 0H0z" fill={C.ask} /></svg>sold</span>
        </div>
      </div>
    </div>
  )
}

function Slider({ id, name, sym, index, max, text: shown, onChange }: {
  id: string
  name: string
  sym?: string
  index: number
  max: number
  text: string
  onChange: (i: number) => void
}) {
  return (
    <div className="sim-slider">
      <label htmlFor={id}>
        {name} {sym && <span className="mono ink">{sym}</span>}
      </label>
      <input id={id} className="range" type="range" min={0} max={max} step={1} value={index} aria-valuetext={shown} onChange={(e) => onChange(Number(e.target.value))} />
      <output htmlFor={id} className="mono qx-val">{shown}</output>
    </div>
  )
}

/** The accounting of a run: the first four add up to the net PnL. */
const TILES: { k: string; f: (s: SimSummary) => number; d: number; strong?: boolean }[] = [
  { k: 'Spread earned', f: (s) => s.spread_capture, d: 1 },
  { k: 'Inventory', f: (s) => s.inventory_pnl, d: 1 },
  { k: 'Maker fees', f: (s) => -s.maker_fees, d: 1 },
  { k: 'Closing cost', f: (s) => -(s.eod_walk_cost + s.eod_taker_fee), d: 1 },
  { k: 'Net PnL', f: (s) => s.pnl_net, d: 1, strong: true },
  { k: 'Fills', f: (s) => s.fills, d: 0 },
]

const signed = (v: number, d: number) => (v > 0 && d > 0 ? '+' : '') + num(v, d)

export default function SimRunner({ manifest }: { manifest: DemoManifest }) {
  useTheme()
  const [p, setP] = useState(DEFAULTS)
  // `base` is the first run, at the default settings; every later run is compared with it.
  const [runs, setRuns] = useState<{ now: SimResult; base: SimResult } | null>(null)
  const [error, setError] = useState<string | null>(null)
  // The engine starts by itself, except on a connection that asks to save data.
  const [on, setOn] = useState(() => !(navigator as { connection?: { saveData?: boolean } }).connection?.saveData)
  const worker = useRef<{ w: Worker; busy: boolean; next: SimParams | null } | null>(null)

  useEffect(
    () => () => {
      worker.current?.w.terminate()
      worker.current = null
    },
    [],
  )

  // A run takes about 0.1 s, so each change of a control starts one. While one is running only
  // the latest settings are kept.
  useEffect(() => {
    if (!on) return
    const id = window.setTimeout(() => {
      const params: SimParams = { ...p, warmup_min: manifest.warmup_min }
      let c = worker.current
      if (!c) {
        c = { w: new Worker(new URL('../sim/worker.ts', import.meta.url), { type: 'module' }), busy: false, next: null }
        const me = c
        worker.current = c
        const post = (q: SimParams) => {
          me.busy = true
          const msg: ToWorker = { type: 'run', base: import.meta.env.BASE_URL, params: q }
          me.w.postMessage(msg)
        }
        me.w.onmessage = (ev: MessageEvent<FromWorker>) => {
          const m = ev.data
          if (m.type === 'status') return
          me.busy = false
          if (m.type === 'error') setError(m.message)
          else {
            setError(null)
            setRuns((r) => ({ now: m.result, base: r?.base ?? m.result }))
          }
          if (me.next) {
            const q = me.next
            me.next = null
            post(q)
          }
        }
        me.w.onerror = () => {
          setError('the simulation worker could not start')
          me.w.terminate()
          worker.current = null
          setOn(false)
        }
        post(params)
      } else if (c.busy) c.next = params
      else {
        c.busy = true
        const msg: ToWorker = { type: 'run', base: import.meta.env.BASE_URL, params }
        c.w.postMessage(msg)
      }
    }, 80)
    return () => window.clearTimeout(id)
  }, [p, on, manifest])

  const set = (d: Partial<typeof DEFAULTS>) => setP((o) => ({ ...o, ...d }))
  const pick = (arr: number[], v: number) => Math.max(0, arr.indexOf(v))
  const now = runs?.now
  const isBase = (Object.keys(DEFAULTS) as (keyof typeof DEFAULTS)[]).every((k) => p[k] === DEFAULTS[k])
  const size = ((manifest.files['slice.bin.gz'].bytes + manifest.files['signal.bin.gz'].bytes + 1.4e5) / 1e6).toFixed(1)

  return (
    <div className="sim">
      <div className="sim-controls">
        <Slider id="sim-g" name="Risk aversion" sym="γ" index={pick(GAMMAS, p.gamma)} max={GAMMAS.length - 1} text={String(p.gamma)} onChange={(i) => set({ gamma: GAMMAS[i] })} />
        <Slider id="sim-a" name="Signal weight" sym="α" index={Math.round(p.alpha * 10)} max={20} text={p.alpha.toFixed(1)} onChange={(i) => set({ alpha: i / 10 })} />
        <Slider id="sim-l" name="Latency" index={pick(LATENCIES_MS, p.latency_us / 1000)} max={LATENCIES_MS.length - 1} text={`${p.latency_us / 1000} ms`} onChange={(i) => set({ latency_us: LATENCIES_MS[i] * 1000 })} />
        <Slider id="sim-f" name="Maker fee" index={(p.maker_bps + 1) * 2} max={10} text={`${num(p.maker_bps, 1)} bp`} onChange={(i) => set({ maker_bps: i / 2 - 1 })} />
        <Slider id="sim-n" name="Order size" index={pick(NOTIONALS, p.order_notional)} max={NOTIONALS.length - 1} text={p.order_notional.toLocaleString('en-US')} onChange={(i) => set({ order_notional: NOTIONALS[i] })} />
        <Slider id="sim-q" name="Inventory limit" index={p.q_max_units - 1} max={19} text={`${p.q_max_units} orders`} onChange={(i) => set({ q_max_units: i + 1 })} />
        <div className="sim-cancel">
          <span id="sim-c">Where cancels occur in the queue</span>
          <div className="seg-group" role="group" aria-labelledby="sim-c">
            {CANCELS.map((c) => (
              <button key={c.v} type="button" className="btn btn-seg" aria-pressed={p.cancel_model === c.v} onClick={() => set({ cancel_model: c.v })}>
                {c.label}
              </button>
            ))}
          </div>
        </div>
        <p className="sim-hint">Each change reruns the engine. Start with the maker fee, the largest cost at the default settings.</p>
        <div className="sim-foot">
          <button type="button" className="btn" disabled={isBase} onClick={() => setP(DEFAULTS)}>
            Reset
          </button>
          <p role="status">
            {error
              ? `The run failed: ${error}.`
              : now
                ? `${manifest.n_events.toLocaleString('en-US')} events in ${num(now.wall_ms, 0)} ms on this device`
                : on
                  ? 'Starting the engine'
                  : `The engine and its market are a ${size} MB download`}
          </p>
        </div>
      </div>
      <div className="sim-results">
        {now ? (
          <>
            <dl className="sim-tiles">
              {TILES.map((t) => (
                <div key={t.k} className={t.strong ? 'strong' : undefined}>
                  <dt>{t.k}</dt>
                  <dd>{signed(t.f(now.summary), t.d)}</dd>
                  <dd className="sim-was">{now === runs.base ? '\u00a0' : `default ${signed(t.f(runs.base.summary), t.d)}`}</dd>
                </div>
              ))}
            </dl>
            <Chart result={now} manifest={manifest} />
            {!(now.summary.ledger_ok && now.summary.engine_ok && now.summary.qmax_ok) && (
              <p role="alert">An internal accounting check failed in this run, so its numbers should not be used.</p>
            )}
          </>
        ) : (
          <div className="fig-placeholder sim-empty">
            {on ? (
              <span>Running…</span>
            ) : (
              <button type="button" className="btn" onClick={() => setOn(true)}>
                Run the simulator
              </button>
            )}
          </div>
        )}
      </div>
    </div>
  )
}
