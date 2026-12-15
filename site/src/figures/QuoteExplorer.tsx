import { useCallback, useEffect, useMemo, useRef, useState } from 'react'
import { useInView, useReducedMotion, useTicker } from '../lib/motion'

// Port of QuoteExplorer.dc.html: interactive explainer of the AS reservation
// price r, the forecast shift r' = r + alpha*s_hat*s, and the quotes r' -/+ delta/2 on
// the tick grid. SVG (about 200 elements); quote lines ease toward their
// targets on a 70 ms tick that only runs while the figure is on screen.
// Parameters, contract and depth bars are illustrative.

interface Params {
  qPos: number
  gPos: number
  sPos: number
  aPos: number
}
interface Disp {
  r: number
  rp: number
  bid: number
  ask: number
}

function targets(st: Params) {
  const S = 2500.05
  const P0 = 2500.0
  const TICK = 0.1
  const SIG2TAU = 0.1
  const K = 2.5
  const q = st.qPos - 10
  const g = st.gPos / 100
  const sh = (st.sPos - 30) / 10
  const a = st.aPos / 20
  const toT = (p: number) => Math.round(((p - P0) / TICK) * 1e6) / 1e6
  const inv = q * g * SIG2TAU
  const r = S - inv
  const d1 = g * SIG2TAU
  const d2 = (2 / g) * Math.log(1 + g / K)
  const delta = d1 + d2
  const deltaT = Math.min(9, Math.max(2, delta / TICK))
  const ml = a * sh * 1e-4 * S
  const rpRaw = r + ml
  const sT = 0.5
  const rT = toT(r)
  const rpRawT = toT(rpRaw)
  const lim = 1.5 * deltaT
  const rpT = Math.min(sT + lim, Math.max(sT - lim, rpRawT))
  const clamped = Math.abs(rpT - rpRawT) > 1e-6
  const bidT = Math.floor(rpT - deltaT / 2 + 1e-6)
  let askT = Math.ceil(rpT + deltaT / 2 - 1e-6)
  if (askT <= bidT) askT = bidT + 1
  return { S, P0, TICK, SIG2TAU, K, q, g, sh, a, inv, r, d1, d2, delta, deltaT, ml, rpRaw, sT, rT, rpRawT, rpT, clamped, bidT, askT }
}
type Targets = ReturnType<typeof targets>
const toDisp = (tg: Targets): Disp => ({ r: tg.rT, rp: tg.rpT, bid: tg.bidT, ask: tg.askT })

/** One sentence on what the last control change did to r, r′ and the quotes. */
function describeChange(a: Targets, b: Targets, what: string): string {
  const px = (T: number) => (b.P0 + T * b.TICK).toFixed(1)
  const mv: string[] = []
  const dr = b.r - a.r
  if (Math.abs(dr) >= 0.0005) mv.push(`r moved ${dr > 0 ? 'up' : 'down'} ${(Math.abs(dr) / b.TICK).toFixed(1)} ticks`)
  const drp = b.rpRaw - b.r - (a.rpRaw - a.r)
  if (Math.abs(drp) >= 0.0005) mv.push(`the forecast shift αŝs changed by ${drp > 0 ? '+' : '−'}${(Math.abs(drp) / b.TICK).toFixed(1)} ticks`)
  if (a.bidT !== b.bidT) mv.push(`bid ${px(a.bidT)} → ${px(b.bidT)}`)
  if (a.askT !== b.askT) mv.push(`ask ${px(a.askT)} → ${px(b.askT)}`)
  const sa = a.askT - a.bidT
  const sb = b.askT - b.bidT
  if (sa !== sb) mv.push(`quoted spread ${sa} → ${sb} ticks`)
  if (!mv.length) return what + ': nothing visible moved.'
  if (a.bidT === b.bidT && a.askT === b.askT)
    mv.push('but the quotes stayed on the same ticks, because the move was smaller than the rounding to the tick grid')
  return what + ': ' + mv.join(', ') + '.'
}

const INIT: Params = { qPos: 10, gPos: 30, sPos: 30, aPos: 0 }
const PRESETS: { label: string; v: Params }[] = [
  { label: 'Reset', v: { qPos: 10, gPos: 30, sPos: 30, aPos: 0 } },
  { label: 'Long inventory', v: { qPos: 18, gPos: 50, sPos: 30, aPos: 0 } },
  { label: 'Up forecast', v: { qPos: 10, gPos: 30, sPos: 50, aPos: 16 } },
  { label: 'Tug of war', v: { qPos: 16, gPos: 50, sPos: 55, aPos: 16 } },
]

const RH = 12.5
const YMID = 281.5
const IMIN = -18
const IMAX = 19
const yOf = (T: number) => YMID - (T - 0.5) * RH
const fx = (v: number, n: number) => v.toFixed(n)
const sg = (v: number, n: number) => (v > 0 ? '+' : v < 0 ? '−' : '') + Math.abs(v).toFixed(n)

export default function QuoteExplorer() {
  const reduced = useReducedMotion()
  const [st, setSt] = useState<Params>(INIT)
  const tg = useMemo(() => targets(st), [st])
  const [change, setChange] = useState('Move a slider or pick a preset; this line says what changed.')
  const update = (next: Params, what: (a: Targets, b: Targets) => string) => {
    const a = targets(st)
    const b = targets(next)
    setChange(describeChange(a, b, what(a, b)))
    setSt(next)
  }
  const [anim, setAnim] = useState<{ t: number; d: Disp }>(() => ({ t: 0, d: toDisp(targets(INIT)) }))
  const tgRef = useRef(tg)
  useEffect(() => {
    tgRef.current = tg
  }, [tg])

  const root = useRef<HTMLDivElement>(null)
  const inView = useInView(root)
  const onTick = useCallback((steps: number) => {
    setAnim((s) => {
      let { t, d } = s
      const to = toDisp(tgRef.current)
      const ease = (cur: number, end: number) => (Math.abs(end - cur) < 0.01 ? end : cur + (end - cur) * 0.2)
      for (let i = 0; i < steps; i++) {
        t += 1
        d = { r: ease(d.r, to.r), rp: ease(d.rp, to.rp), bid: ease(d.bid, to.bid), ask: ease(d.ask, to.ask) }
      }
      return { t, d }
    })
  }, [])
  useTicker(inView && !reduced, 70, onTick)

  // Reduced motion: no easing, no breathing; lines sit on their targets.
  const d = reduced ? toDisp(tg) : anim.d
  const t = reduced ? 0 : anim.t
  const px = (T: number) => (tg.P0 + T * tg.TICK).toFixed(1)

  const rows: { ly: number; by: number; bh: number; w: number; f: string; ty: number; p: string; tc: string; fw: number; z: number }[] = []
  for (let i = IMIN; i <= IMAX; i++) {
    const bid = i <= 0
    const n = bid ? -i : i - 1
    const yc = yOf(i)
    let z =
      0.22 +
      0.5 * (1 - Math.exp(-n / 4.5)) +
      0.2 * Math.pow(Math.sin(n * 1.9 + (bid ? 0.4 : 2.1)), 2) +
      0.06 * Math.sin(t * 0.05 + n * 0.7 + (bid ? 0 : 1.3))
    z = Math.min(1, Math.max(0.08, z))
    const ours = i === tg.bidT || i === tg.askT
    const best = i === 0 || i === 1
    rows.push({
      ly: yc + RH / 2,
      by: yc - RH / 2 + 1.5,
      bh: RH - 3,
      w: z * 150,
      f: bid ? 'hsl(216,56%,86%)' : 'hsl(12,58%,87%)',
      ty: yc + 3.6,
      p: px(i),
      tc: ours || best ? '#16181D' : '#6B6E76',
      fw: ours ? 600 : 400,
      z,
    })
  }
  const ours: { x: number; y: number; h: number; f: string }[] = []
  const addOur = (T: number, f: string) => {
    if (T < IMIN || T > IMAX) return
    const row = rows[T - IMIN]
    ours.push({ x: 84 + row.z * 150 + 1.5, y: row.by, h: row.bh, f })
  }
  addOur(tg.bidT, '#1F4E99')
  addOur(tg.askT, '#B4442C')

  const ys = yOf(tg.sT)
  const yr = yOf(d.r)
  const yrp = yOf(d.rp)
  const ybid = yOf(d.bid)
  const yask = yOf(d.ask)

  const arrows: { x: number; y1: number; y2: number; c: string; label: string; tx: number; ty: number; head: string }[] = []
  const addArrow = (x: number, y1: number, y2: number, c: string, label: string) => {
    if (Math.abs(y2 - y1) < 7) return
    const dir = y2 > y1 ? 1 : -1
    arrows.push({
      x,
      y1,
      y2: y2 - dir * 5,
      c,
      label,
      tx: x + 6,
      ty: (y1 + y2) / 2 + 4,
      head: `${fx(x - 3.5, 2)},${fx(y2 - dir * 6, 2)} ${fx(x + 3.5, 2)},${fx(y2 - dir * 6, 2)} ${fx(x, 2)},${fx(y2, 2)}`,
    })
  }
  addArrow(266, ys, yr, '#4A4D55', '−qγσ²τ')
  addArrow(338, yr, yrp, '#16181D', '+αŝs')

  const L = [
    { y: yask, t: 'ask ' + px(tg.askT), c: '#B4442C', fw: 600 },
    { y: yrp, t: 'r′ ' + fx(tg.P0 + tg.rpT * tg.TICK, 3), c: '#16181D', fw: 400 },
    { y: yr, t: 'r ' + fx(tg.r, 3), c: '#4A4D55', fw: 400 },
    { y: ys, t: 's ' + fx(tg.S, 2), c: '#4A4D55', fw: 400 },
    { y: ybid, t: 'bid ' + px(tg.bidT), c: '#1F4E99', fw: 600 },
  ].map((o, k) => ({ ...o, k }))
  L.sort((u, v) => u.y - v.y || u.k - v.k)
  const GAP = 15
  const TOP = 50
  const BOT = 518
  const pos = L.map((o) => o.y)
  for (let k = 0; k < pos.length; k++) pos[k] = k === 0 ? Math.max(pos[k], TOP) : Math.max(pos[k], pos[k - 1] + GAP)
  if (pos[pos.length - 1] > BOT) {
    pos[pos.length - 1] = BOT
    for (let k = pos.length - 2; k >= 0; k--) pos[k] = Math.min(pos[k], pos[k + 1] - GAP)
  }
  const labels = L.map((o, k) => ({ ...o, ty: pos[k] + 4, lead: `430,${fx(o.y, 2)} 436,${fx(o.y, 2)} 446,${fx(pos[k], 2)}` }))

  // narrative
  const parts: string[] = []
  const invT = tg.inv / tg.TICK
  if (tg.q === 0) parts.push('Flat inventory: the reservation price sits on the mid.')
  else if (Math.abs(invT) < 0.5) parts.push('Risk aversion is so low that ' + Math.abs(tg.q) + ' lots barely skew the quotes.')
  else if (tg.q > 0) parts.push('Long ' + tg.q + ' lots pushes both quotes down: we sell more eagerly and buy less.')
  else parts.push('Short ' + -tg.q + ' lots pushes both quotes up: we buy back more eagerly.')
  const against =
    tg.q !== 0 && Math.abs(invT) >= 0.5 && tg.a > 0 && tg.sh !== 0 && Math.sign(tg.ml) === Math.sign(tg.inv)
  if (tg.a === 0 || tg.sh === 0)
    parts.push('With ' + (tg.a === 0 ? 'α = 0' : 'a flat forecast') + ' the signal is ignored: this is exactly Avellaneda–Stoikov.')
  else if (against) parts.push('The ' + (tg.sh > 0 ? 'up' : 'down') + ' forecast pulls against that skew.')
  else if (tg.sh > 0) parts.push('The forecast points up: the ask steps back, the bid steps forward.')
  else parts.push('The forecast points down: the bid steps back, the ask steps forward.')
  if (tg.bidT >= 1) parts.push('The bid now crosses the best ask and would pay the 5.0 bp taker fee.')
  else if (tg.askT <= 0) parts.push('The ask now crosses the best bid and would pay the 5.0 bp taker fee.')
  else if (tg.clamped)
    parts.push('To keep the quotes on this ladder, the figure clamps r′ to 1.5δ from the mid (a display limit, not part of the model).')

  const sliders: { id: string; name: string; sym: string; key: keyof Params; min: number; max: number; text: string }[] = [
    { id: 'qx-q', name: 'Inventory', sym: 'q', key: 'qPos', min: 0, max: 20, text: sg(tg.q, 0) + ' lots' },
    { id: 'qx-g', name: 'Risk aversion', sym: 'γ', key: 'gPos', min: 1, max: 100, text: fx(tg.g, 2) },
    { id: 'qx-s', name: 'Forecast', sym: 'ŝ', key: 'sPos', min: 0, max: 60, text: sg(tg.sh, 1) + ' bp' },
    { id: 'qx-a', name: 'Signal weight', sym: 'α', key: 'aPos', min: 0, max: 20, text: fx(tg.a, 2) },
  ]

  const rpShown = fx(tg.P0 + tg.rpT * tg.TICK, 3)
  const dClamp = tg.delta / tg.TICK > 9 || tg.delta / tg.TICK < 2
  const formulas = [
    { lhs: 'r = s − qγσ²τ', rhs: `= ${fx(tg.S, 2)} − (${sg(tg.q, 0)})(${fx(tg.g, 2)})(${fx(tg.SIG2TAU, 2)}) = ${fx(tg.r, 3)}` },
    {
      lhs: 'δ = γσ²τ + (2/γ)ln(1+γ/k)',
      rhs: `= ${fx(tg.d1, 3)} + ${fx(tg.d2, 3)} = ${fx(tg.delta, 3)}${dClamp ? ' → ' + fx(tg.deltaT * tg.TICK, 2) : ''}`,
    },
    { lhs: 'αŝs', rhs: `= (${fx(tg.a, 2)})(${sg(tg.sh, 1)} bp)(${fx(tg.S, 2)}) = ${sg(tg.ml, 3)}` },
    { lhs: 'r′ = r + αŝs', rhs: `= ${fx(tg.rpRaw, 3)}${tg.clamped ? ' → shown at ' + rpShown + ' (display clamp)' : ''}` },
    { lhs: 'bid, ask = r′ ∓ δ/2', rhs: `= ${px(tg.bidT)} / ${px(tg.askT)} · ${tg.askT - tg.bidT} ticks, rounded out` },
  ]
  const aria = `Price ladder with illustrative resting depth. Mid ${fx(tg.S, 2)}, reservation price ${fx(tg.r, 3)}, ML-shifted ${rpShown}, bid ${px(tg.bidT)}, ask ${px(tg.askT)}. Illustrative parameters.`

  return (
    <div className="qx" ref={root}>
      <div className="qx-chart">
        <svg viewBox="0 0 560 560" role="img" aria-label={aria}>
          <text x="72" y="26" className="svg-kicker" textAnchor="end">PRICE</text>
          <text x="84" y="26" className="svg-kicker">RESTING DEPTH</text>
          <text x="450" y="26" className="svg-kicker">QUOTES</text>
          <line x1="16" y1="36" x2="552" y2="36" stroke="#E3E2DC" />
          <rect x="84" y={Math.min(yask, ybid)} width="346" height={Math.abs(ybid - yask)} fill="#F4F3EE" />
          {rows.map((rw, i) => (
            <g key={i}>
              <line x1="84" y1={rw.ly} x2="430" y2={rw.ly} stroke="#EFEEE9" strokeWidth="0.5" />
              <rect x="84" y={rw.by} width={rw.w} height={rw.bh} fill={rw.f} />
              <text x="72" y={rw.ty} fill={rw.tc} className="svg-mono" fontSize="10.5" fontWeight={rw.fw} textAnchor="end">
                {rw.p}
              </text>
            </g>
          ))}
          {ours.map((o, i) => (
            <rect key={i} x={o.x} y={o.y} width="12" height={o.h} fill={o.f} />
          ))}
          <line x1="84" y1={ys} x2="430" y2={ys} stroke="#16181D" strokeWidth="0.75" strokeDasharray="2 3" />
          <line x1="84" y1={yr} x2="430" y2={yr} stroke="#6B6E76" strokeDasharray="6 4" />
          <line x1="84" y1={yrp} x2="430" y2={yrp} stroke="#16181D" />
          <line x1="84" y1={ybid} x2="430" y2={ybid} stroke="#1F4E99" strokeWidth="2" />
          <line x1="84" y1={yask} x2="430" y2={yask} stroke="#B4442C" strokeWidth="2" />
          {arrows.map((ar, i) => (
            <g key={i}>
              <line x1={ar.x} y1={ar.y1} x2={ar.x} y2={ar.y2} stroke={ar.c} strokeWidth="1.25" />
              <polygon points={ar.head} fill={ar.c} />
              <text x={ar.tx} y={ar.ty} fill={ar.c} className="svg-mono" fontSize="11">
                {ar.label}
              </text>
            </g>
          ))}
          <line x1="404" y1={ybid} x2="404" y2={yask} stroke="#16181D" />
          <line x1="399" y1={ybid} x2="409" y2={ybid} stroke="#16181D" />
          <line x1="399" y1={yask} x2="409" y2={yask} stroke="#16181D" />
          <text x="412" y={(ybid + yask) / 2 + 4} fill="#16181D" className="svg-mono" fontSize="12">δ</text>
          {labels.map((lb) => (
            <g key={lb.k}>
              <polyline points={lb.lead} fill="none" stroke={lb.c} strokeWidth="0.75" />
              <text x="450" y={lb.ty} fill={lb.c} className="svg-mono" fontSize="12" fontWeight={lb.fw}>
                {lb.t}
              </text>
            </g>
          ))}
          <line x1="16" y1="528" x2="552" y2="528" stroke="#E3E2DC" />
          <rect x="16" y="539" width="12" height="9" fill="#1F4E99" />
          <rect x="30" y="539" width="12" height="9" fill="#B4442C" />
          <text x="50" y="547" className="svg-small">our orders, joining the back of each FIFO queue</text>
          <line x1="330" y1="543.5" x2="354" y2="543.5" stroke="#6B6E76" strokeDasharray="6 4" />
          <text x="360" y="547" className="svg-small">r (AS)</text>
          <line x1="412" y1="543.5" x2="436" y2="543.5" stroke="#16181D" />
          <text x="442" y="547" className="svg-small">r′ (AS + ML)</text>
        </svg>
      </div>

      <div className="qx-panel">
        <p aria-live="polite" className="qx-sentence">
          {parts.join(' ')}
        </p>
        <p className="change-line qx-change" aria-live="polite">
          <span className="k">WHAT JUST CHANGED</span>
          {change}
        </p>
        <div className="readouts qx-readouts">
          <span>
            mid <b>{fx(tg.S, 2)}</b>
          </span>
          <span>
            r <b>{fx(tg.r, 3)}</b>
          </span>
          <span>
            r′ <b>{rpShown}</b>
          </span>
          <span>
            bid <b className="c-bid">{px(tg.bidT)}</b>
          </span>
          <span>
            ask <b className="c-ask">{px(tg.askT)}</b>
          </span>
          <span>
            spread <b>{tg.askT - tg.bidT} ticks</b>
          </span>
          <span>
            centre vs mid <b>{sg((tg.bidT + tg.askT) / 2 - tg.sT, 1)} ticks</b>
          </span>
        </div>
        <div className="qx-sliders">
          {sliders.map((sl) => (
            <div key={sl.id} className="qx-slider">
              <label htmlFor={sl.id}>
                {sl.name} <span className="mono ink">{sl.sym}</span>
              </label>
              <input
                className="range"
                id={sl.id}
                type="range"
                min={sl.min}
                max={sl.max}
                step={1}
                value={st[sl.key]}
                aria-valuetext={sl.text}
                onChange={(e) => {
                  const next = { ...st, [sl.key]: Number(e.target.value) }
                  update(next, (_a, b) => {
                    const nt = sliders.find((x) => x.key === sl.key)!
                    const after = { q: sg(b.q, 0) + ' lots', γ: fx(b.g, 2), ŝ: sg(b.sh, 1) + ' bp', α: fx(b.a, 2) }[nt.sym]
                    return `${nt.name} ${nt.sym}: ${nt.text} → ${after}`
                  })
                }}
              />
              <output htmlFor={sl.id} className="mono qx-val">
                {sl.text}
              </output>
            </div>
          ))}
        </div>
        <div className="btn-row" role="group" aria-label="Presets">
          {PRESETS.map((p) => {
            const on = p.v.qPos === st.qPos && p.v.gPos === st.gPos && p.v.sPos === st.sPos && p.v.aPos === st.aPos
            return (
              <button key={p.label} type="button" className="btn btn-sq" aria-pressed={on} onClick={() => update(p.v, () => 'Preset “' + p.label + '”')}>
                {p.label}
              </button>
            )
          })}
        </div>
        <div className="qx-formulas">
          {formulas.map((f) => (
            <div key={f.lhs} className="qx-formula">
              <span className="lhs">{f.lhs}</span>
              <span className="rhs">{f.rhs}</span>
            </div>
          ))}
        </div>
        <div className="qx-params">
          <span className="mono">σ = 0.10 per √second, τ = 10 s (σ²τ = 0.10), k = 2.5, tick 0.1, s = 2500.05</span>.
          Formulas as implemented; parameter values and the contract are illustrative. Depth bars are illustrative, not
          replayed data.
        </div>
      </div>
    </div>
  )
}
