import { useEffect, useRef, useState } from 'react'
import { CanvasTip } from '../components/FigureKit'
import { FONT, line, text, useCanvasFigure, useElementWidth } from '../lib/canvas'
import { C, useTheme } from '../lib/theme'
import type { Tip } from '../lib/orbit'
import {
  CANCEL_MODELS, FILL, FILL_COLS, TRACE, TRACE_COLS, type FromWorker, type SimParams, type SimResult, type DemoManifest, type ToWorker,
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
  { s: 0, label: 'Whole run' },
]
const CANCELS = [
  { v: CANCEL_MODELS.uniform, label: 'Uniform' },
  { v: CANCEL_MODELS.front, label: 'Front (optimistic)' },
  { v: CANCEL_MODELS.back, label: 'Back (pessimistic)' },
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

const PRICE_H = 260
const SMALL_H = 84
const GAP_H = 44
const GAP1 = 64 // room for the time labels of the top panel
const TOP = 24
const HEIGHT = TOP + PRICE_H + GAP1 + GAP_H + 2 * SMALL_H + 28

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
    title('Synthetic market: mid price, our quotes and fills', 12)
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
      title(name, y - 12)
      if (span) {
        ctx.fillStyle = C.band
        ctx.fillRect(ox(t0 + s0 * 1e6), y, ox(t0 + (s0 + spanS) * 1e6) - ox(t0 + s0 * 1e6), SMALL_H)
      }
      const [lo, hi] = extent(trace, col, 0, n, [0, 0])
      const m = Math.max((hi - lo) * 0.08, 1e-9 + (hi === lo ? 1 : 0))
      const s = axis(y, SMALL_H, (lo - m) * k, (hi + m) * k, fmt, 3)
      path(col, 0, n, ox, (v) => s(v * k), C.ink, 1.5, stepped)
      if (span)
        for (const b of [s0, s0 + spanS]) line(ctx, ox(t0 + b * 1e6), y, ox(t0 + b * 1e6), y + SMALL_H, C.neutral)
    }
    small(y2, 'Inventory, whole run (units)', TRACE.position_lots, lot, (v) => num(v, 3), true)
    small(y3, 'Net PnL marked to mid, whole run', TRACE.equity, 1, (v) => num(v, 0), false)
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
      <div className="fig-legend" aria-hidden="true">
        <span><i className="sim-key" style={{ background: C.ink }} />mid</span>
        <span><i className="sim-key" style={{ background: C.bid }} />our bid</span>
        <span><i className="sim-key" style={{ background: C.ask }} />our ask</span>
        <span><svg width="11" height="10"><path d="M5.5 0 11 10H0z" fill={C.bid} /></svg>we bought</span>
        <span><svg width="11" height="10"><path d="M5.5 10 11 0H0z" fill={C.ask} /></svg>we sold</span>
      </div>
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
      <div className="ctl-grid">
        <span className="ctl-label" id="sim-span">TOP PANEL SHOWS</span>
        <div className="seg-group" role="group" aria-labelledby="sim-span">
          {SPANS.map((o) => (
            <button key={o.label} type="button" className="btn btn-seg" aria-pressed={span === o.s} onClick={() => setView({ span: o.s, start })}>
              {o.label}
            </button>
          ))}
        </div>
        <label className="ctl-label" htmlFor="sim-start">WINDOW START</label>
        <div className="ctl-inline">
          <input
            id="sim-start"
            className="range"
            type="range"
            min={0}
            max={Math.max(0, Math.floor(total - spanS))}
            step={1}
            value={Math.floor(s0)}
            disabled={!span}
            aria-valuetext={clock(t0 + s0 * 1e6)}
            onChange={(ev) => setStart(Number(ev.target.value))}
          />
          <output htmlFor="sim-start" className="mono gb-val">{clock(t0 + s0 * 1e6)}</output>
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

const ROWS: { k: string; f: (r: SimResult, lot: number) => string; strong?: boolean }[] = [
  { k: 'Net PnL', f: (r) => num(r.summary.pnl_net, 2), strong: true },
  { k: 'Spread captured', f: (r) => num(r.summary.spread_capture, 2) },
  { k: 'Inventory PnL', f: (r) => num(r.summary.inventory_pnl, 2) },
  { k: 'Maker fees', f: (r) => num(-r.summary.maker_fees, 2) },
  { k: 'Closing the position at the end', f: (r) => num(-(r.summary.eod_walk_cost + r.summary.eod_taker_fee), 2) },
  { k: 'Maker fills', f: (r) => num(r.summary.fills, 0), strong: true },
  { k: 'Largest inventory, units', f: (r, lot) => `${num(r.summary.max_abs_q_lots * lot, 3)} of ${num(r.summary.q_max_lots * lot, 3)}` },
  { k: 'Order size, units', f: (r, lot) => num(r.summary.order_size_lots * lot, 3) },
  { k: 'Risk aversion γ', f: (r) => String(r.params.gamma) },
  { k: 'Latency, ms', f: (r) => String(r.params.latency_us / 1000) },
  { k: 'Maker fee, bp', f: (r) => num(r.params.maker_bps, 1) },
  { k: 'Cancel model', f: (r) => (CANCELS.find((c) => c.v === r.params.cancel_model)?.label ?? '').split(' ')[0] },
  { k: 'Imbalance signal weight α', f: (r) => r.params.alpha.toFixed(1) },
]

export default function SimRunner({ manifest }: { manifest: DemoManifest }) {
  useTheme()
  const [p, setP] = useState(DEFAULTS)
  const [runs, setRuns] = useState<{ now: SimResult; prev: SimResult | null } | null>(null)
  const [status, setStatus] = useState<string | null>(null) // text while busy
  const [error, setError] = useState<string | null>(null)
  const worker = useRef<Worker | null>(null)

  useEffect(
    () => () => {
      worker.current?.terminate()
      worker.current = null
    },
    [],
  )

  const run = () => {
    let w = worker.current
    if (!w) {
      w = new Worker(new URL('../sim/worker.ts', import.meta.url), { type: 'module' })
      worker.current = w
      w.onmessage = (ev: MessageEvent<FromWorker>) => {
        const m = ev.data
        if (m.type === 'status') return setStatus(m.text)
        setStatus(null)
        if (m.type === 'error') return setError(m.message)
        setRuns((r) => ({ now: m.result, prev: r?.now ?? null }))
      }
      w.onerror = () => {
        setStatus(null)
        setError('the simulation worker could not start')
        worker.current?.terminate()
        worker.current = null
      }
    }
    setError(null)
    setStatus('Starting')
    const msg: ToWorker = { type: 'run', base: import.meta.env.BASE_URL, params: { ...p, warmup_min: manifest.warmup_min } }
    w.postMessage(msg)
  }

  const set = (d: Partial<typeof DEFAULTS>) => setP((o) => ({ ...o, ...d }))
  const pick = (arr: number[], v: number) => Math.max(0, arr.indexOf(v))
  const changed = runs && (Object.keys(p) as (keyof typeof p)[]).some((k) => p[k] !== runs.now.params[k])
  const now = runs?.now
  const note = error
    ? `The run failed: ${error}.`
    : status
      ? `${status}.`
      : now
        ? changed
          ? 'Settings changed. The results shown are from the previous settings until you run again.'
          : `Run complete. ${manifest.n_events.toLocaleString('en-US')} events in ${num(now.wall_ms, 0)} ms on this device, ${num(manifest.n_events / now.wall_ms / 1000, 1)} million events per second.`
        : `The first run downloads ${((manifest.files['slice.bin.gz'].bytes + manifest.files['signal.bin.gz'].bytes + 1.4e5) / 1e6).toFixed(1)} MB.`

  return (
    <div className="sim">
      <div className="sim-controls">
        <Slider id="sim-g" name="Risk aversion" sym="γ" index={pick(GAMMAS, p.gamma)} max={GAMMAS.length - 1} text={String(p.gamma)} onChange={(i) => set({ gamma: GAMMAS[i] })} />
        <Slider id="sim-l" name="Order and cancel latency" index={pick(LATENCIES_MS, p.latency_us / 1000)} max={LATENCIES_MS.length - 1} text={`${p.latency_us / 1000} ms`} onChange={(i) => set({ latency_us: LATENCIES_MS[i] * 1000 })} />
        <Slider id="sim-f" name="Maker fee" index={(p.maker_bps + 1) * 2} max={10} text={`${num(p.maker_bps, 1)} bp`} onChange={(i) => set({ maker_bps: i / 2 - 1 })} />
        <Slider id="sim-n" name="Order size" index={pick(NOTIONALS, p.order_notional)} max={NOTIONALS.length - 1} text={`${p.order_notional.toLocaleString('en-US')}`} onChange={(i) => set({ order_notional: NOTIONALS[i] })} />
        <Slider id="sim-q" name="Inventory limit" index={p.q_max_units - 1} max={19} text={`${p.q_max_units} orders`} onChange={(i) => set({ q_max_units: i + 1 })} />
        <Slider id="sim-a" name="Imbalance signal" sym="α" index={Math.round(p.alpha * 10)} max={20} text={p.alpha.toFixed(1)} onChange={(i) => set({ alpha: i / 10 })} />
        <div className="sim-cancel">
          <span id="sim-c">Where cancels ahead of us occur in the queue</span>
          <div className="btn-row" role="group" aria-labelledby="sim-c">
            {CANCELS.map((c) => (
              <button key={c.v} type="button" className="btn btn-sq" aria-pressed={p.cancel_model === c.v} onClick={() => set({ cancel_model: c.v })}>
                {c.label}
              </button>
            ))}
          </div>
        </div>
      </div>
      <div className="sim-run">
        <button type="button" className="btn btn-solid-outline" onClick={run} disabled={status !== null}>
          Run
        </button>
        <button type="button" className="btn" onClick={() => setP(DEFAULTS)}>
          Reset settings
        </button>
        <p className="fig-note" role="status">{note}</p>
      </div>
      {now && (
        <div className="sim-results">
          <Chart result={now} manifest={manifest} />
          <table className="sim-table">
            <caption>Synthetic market with untuned settings. These numbers are not evidence of performance.</caption>
            <thead>
              <tr>
                <th scope="col">Measure</th>
                <th scope="col">This run</th>
                <th scope="col">Previous run</th>
              </tr>
            </thead>
            <tbody>
              {ROWS.map((r) => (
                <tr key={r.k} className={r.strong ? 'strong' : undefined}>
                  <th scope="row">{r.k}</th>
                  <td>{r.f(now, manifest.lot_size)}</td>
                  <td>{runs.prev ? r.f(runs.prev, manifest.lot_size) : '–'}</td>
                </tr>
              ))}
            </tbody>
          </table>
          {!(now.summary.ledger_ok && now.summary.engine_ok && now.summary.qmax_ok) && (
            <p className="fig-note" role="alert">An internal accounting check failed in this run, so its numbers should not be used.</p>
          )}
        </div>
      )}
    </div>
  )
}
