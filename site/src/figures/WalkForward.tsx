import { memo, useCallback, useRef, useState } from 'react'
import { prefersReducedMotion, useInView, useTicker } from '../lib/motion'

// Port of WalkForward.dc.html: schematic of the walk-forward protocol (SPEC
// §7), 8 folds x 12 monthly days. SVG with React state on an 80 ms tick that
// runs only while playing and on screen; static layers are memoised.
// Shows data roles only, no results.

const FT = 40
const NF = 8
const ND = 12
const X0 = 118
const PITCH = 48
const CW = 44
const Y0 = 82
const RP = 34
const CYCLE = NF * FT + 36
const MON = ['Dec', 'Jan', 'Feb', 'Mar', 'Apr', 'May', 'Jun', 'Jul', 'Aug', 'Sep', 'Oct', 'Nov']
const YM = ['2024-12', '2025-01', '2025-02', '2025-03', '2025-04', '2025-05', '2025-06', '2025-07', '2025-08', '2025-09', '2025-10', '2025-11']
const OFF = [0, 31, 62, 90, 121, 151, 182, 212, 243, 274, 304, 335]
const BLUE = '#1F4E99'
const RED = '#B4442C'
const HATCH = 'url(#wfHatch)'
const clamp = (v: number) => Math.max(0, Math.min(1, v))
const ease = (v: number) => v * v * (3 - 2 * v)
const colX = (k: number) => X0 + PITCH * k
const rowY = (r: number) => Y0 + RP * r
type Role = 'train' | 'val' | 'test' | 'future'
const roleOf = (r: number, k: number): Role => {
  const T = r + 4
  return k <= T - 2 ? 'train' : k === T - 1 ? 'val' : k === T ? 'test' : 'future'
}
const c0 = colX(0) + CW / 2
const c11 = colX(ND - 1) + CW / 2
const TX = OFF.map((o) => c0 + (o / OFF[ND - 1]) * (c11 - c0))

const StaticLayer = memo(function StaticLayer() {
  return (
    <>
      <text x={colX(0)} y="22" className="svg-mono" fontSize="12" fill="#6B6E76">2024</text>
      <line x1={colX(0)} y1="30" x2={colX(0) + CW} y2="30" stroke="#C9C7BF" />
      <text x={colX(1)} y="22" className="svg-mono" fontSize="12" fill="#6B6E76">2025</text>
      <line x1={colX(1)} y1="30" x2={colX(ND - 1) + CW} y2="30" stroke="#C9C7BF" />
      <text x="20" y="50" className="svg-kicker">MONTH</text>
      <text x="20" y="66" className="svg-kicker">DAY</text>
      {MON.map((m, k) => (
        <g key={k}>
          <text x={colX(k) + CW / 2} y="50" textAnchor="middle" className="svg-mono" fontSize="13" fill="#3D4048">{m}</text>
          <text x={colX(k) + CW / 2} y="66" textAnchor="middle" className="svg-mono" fontSize="11" fill="#6B6E76">{'d' + (k + 1)}</text>
        </g>
      ))}
      {Array.from({ length: NF * ND }, (_, i) => (
        <rect key={i} x={colX(i % ND)} y={rowY(Math.floor(i / ND))} width={CW} height="26" fill="#FDFDFB" stroke="#C9C7BF" />
      ))}
      <text x="20" y="390" className="svg-kicker">CALENDAR</text>
      <text x="20" y="405" className="svg-kicker">TIME</text>
      {TX.map((x, k) => (
        <line key={k} x1={colX(k) + CW / 2} y1="352" x2={x} y2="383" stroke="#D6D4CC" strokeWidth="0.75" />
      ))}
      {TX.slice(0, -1).map((x, k) => (
        <line key={k} x1={x + 4} y1="393" x2={TX[k + 1] - 4} y2="393" stroke="#9C9EA4" strokeDasharray="2 3" />
      ))}
      <text x="136" y="422" className="svg-mono" fontSize="11" fill="#4A4D55">2024-12-01</text>
      <text x="672" y="422" textAnchor="end" className="svg-mono" fontSize="11" fill="#4A4D55">2025-11-01</text>
      <text x="404" y="422" textAnchor="middle" fontSize="12" fill="#3D4048">One day per month · ~30-day gaps unobserved · marks widened</text>
      <text x="404" y="440" textAnchor="middle" fontSize="12" fill="#6B6E76">Each day is simulated on its own; bootstrap blocks never cross a day boundary.</text>
      <line x1="800" y1="14" x2="800" y2="440" stroke="#E3E2DC" />
      <text x="824" y="24" className="svg-kicker">PROTOCOL · RUN PER SYMBOL</text>
      <rect x="824" y="37" width="14" height="14" fill={BLUE} />
      <text x="845" y="48" fontSize="13" fill="#3D4048">Train</text>
      <rect x="950" y="37" width="14" height="14" fill={HATCH} />
      <text x="971" y="48" fontSize="13" fill="#3D4048">Validate</text>
      <rect x="824" y="59" width="14" height="14" fill={RED} />
      <text x="845" y="70" fontSize="13" fill="#3D4048">Test</text>
      <rect x="950.5" y="59.5" width="13" height="13" fill="#FDFDFB" stroke="#C9C7BF" />
      <text x="971" y="70" fontSize="13" fill="#3D4048">Not yet seen</text>
      <line x1="824" y1="90" x2="1088" y2="90" stroke="#E3E2DC" />
      <line x1="824" y1="312" x2="1088" y2="312" stroke="#E3E2DC" />
      <rect x={colX(0) - 4} y="74" width={colX(3) + CW - colX(0) + 8} height={rowY(NF - 1) + 34 - 74} fill="none" stroke="#9A5B12" strokeWidth="1.2" strokeDasharray="5 3" />
      <text x={colX(0) - 2} y="366" fontSize="11.5" fontWeight="600" fill="#9A5B12" stroke="#FDFDFB" strokeWidth="4" paintOrder="stroke" letterSpacing="0.04em">DEV DAYS d1–d4 · NEVER TESTED</text>
      <text x="824" y="420" fontSize="12" fontWeight="600" fill="#9A5B12">Dev days d1–d4 (SPEC §7.1)</text>
      <text x="824" y="437" fontSize="12" fill="#4A4D55">All development happens here; never a test day.</text>
    </>
  )
})

const RULES = [
  { n: '1', t: 'Train only on the past', l1: 'Fit on d1 … d(i−2), an expanding', l2: 'window ending before validation.', col: BLUE },
  { n: '2', t: 'Tune only on validation', l1: 'α, γ and hyperparameters set on', l2: 'd(i−1); AS gets the same search.', col: '#6B6E76' },
  { n: '3', t: 'Test exactly once', l1: 'Traded once with settings frozen.', l2: 'Later folds may train on it.', col: RED },
]

export default function WalkForward() {
  const [tick, setTick] = useState(() => (prefersReducedMotion() ? NF * FT : 0))
  const [playing, setPlaying] = useState(() => !prefersReducedMotion())
  const [hoverF, setHoverF] = useState<number | null>(null)
  const root = useRef<HTMLDivElement>(null)
  const inView = useInView(root)
  const onTick = useCallback((n: number) => setTick((t) => (t + n) % CYCLE), [])
  useTicker(playing && inView, 80, onTick)

  const pick = (r: number) => {
    setTick(((r + NF) % NF) * FT + FT - 1)
    setPlaying(false)
  }
  // Hovering a fold row previews it fully drawn, without touching the animation state.
  const view = hoverF !== null ? hoverF * FT + FT - 1 : tick
  const hold = view >= NF * FT
  const F = hold ? NF : Math.floor(view / FT)
  const P = hold ? 1 : (view % FT) / FT
  const appear = (r: number, k: number) => {
    if (r !== F) return 1
    const T = r + 4
    const role = roleOf(r, k)
    if (role === 'train') return clamp((P - (0.08 + (0.3 * k) / (T - 1))) / 0.06)
    if (role === 'val') return clamp((P - 0.42) / 0.06)
    if (role === 'test') return clamp((P - 0.6) / 0.06)
    return 0
  }
  const rowOp = (r: number) => (r < F ? 0.9 : r === F ? 1 : 0.16)

  const roleCells: { x: number; y: number; f: string; o: number }[] = []
  for (let r = 0; r < NF; r++)
    for (let k = 0; k < ND; k++) {
      const role = roleOf(r, k)
      if (role === 'future') continue
      const o = rowOp(r) * appear(r, k)
      if (o <= 0.001) continue
      roleCells.push({ x: colX(k), y: rowY(r), f: role === 'train' ? BLUE : role === 'val' ? HATCH : RED, o })
    }

  let bandY = 0
  if (!hold) {
    const cur = rowY(F) - 4
    const prev = F === 0 ? cur : rowY(F - 1) - 4
    bandY = prev + (cur - prev) * ease(clamp(P / 0.12))
  }

  const cellLabels: { x: number; y: number; t: string; f: string; h: string; o: number }[] = []
  if (!hold) {
    const T = F + 4
    const y = rowY(F) + 17.5
    cellLabels.push({ x: (colX(0) + colX(T - 2) + CW) / 2, y, t: 'train', f: '#FDFDFB', h: BLUE, o: appear(F, T - 2) })
    cellLabels.push({ x: colX(T - 1) + CW / 2, y, t: 'val', f: '#16181D', h: '#DEDDD6', o: appear(F, T - 1) })
    cellLabels.push({ x: colX(T) + CW / 2, y, t: 'test', f: '#FDFDFB', h: RED, o: appear(F, T) })
  }

  const stamps: { o: number; cy: number; lx: number; tf: string; r: number }[] = []
  const last = hold ? NF - 1 : F
  for (let r = 0; r <= last; r++) {
    let a = 1
    if (r === F) a = clamp((P - 0.74) / 0.08)
    if (a <= 0) continue
    const sc = 1 + 0.18 * (1 - ease(a))
    const cy = rowY(r) + 13
    stamps.push({ o: ease(a), cy, lx: colX(r + 4) + CW + 2, tf: `translate(745 ${cy}) rotate(-5) scale(${sc.toFixed(3)})`, r })
  }

  const fr = hold ? NF - 1 : F
  const activeRule = hold ? -1 : P < 0.42 ? 0 : P < 0.6 ? 1 : 2

  return (
    <div className="fig-wf" ref={root}>
      <div className="fig-stage">
        <svg
          viewBox="0 0 1100 452"
          className="fig-svg"
          role="img"
          aria-label="Schematic of walk-forward validation. Twelve monthly days, December 2024 to November 2025, are columns; eight folds are rows. In each fold the earlier days train the model, the day before the test day is used only for tuning, and the test day is traded exactly once and stamped as used. A timeline below shows the days are one per month with unobserved gaps between them. Days d1 to d4 are development days and are never tested. This is a diagram of the protocol and shows no results."
        >
          <defs>
            <pattern id="wfHatch" width="5" height="5" patternUnits="userSpaceOnUse" patternTransform="rotate(45)">
              <rect x="0" y="0" width="5" height="5" fill="#DEDDD6" />
              <line x1="0" y1="0" x2="0" y2="5" stroke="#6B6E76" strokeWidth="1.3" />
            </pattern>
          </defs>
          {!hold && (
            <>
              <rect x="12" y={bandY} width="782" height="34" fill="#F4F3EE" />
              <rect x="12" y={bandY} width="2" height="34" fill="#16181D" />
            </>
          )}
          <StaticLayer />
          {Array.from({ length: NF }, (_, r) => {
            const on = r === F
            return (
              <text key={r} x="24" y={rowY(r) + 17.5} fontSize="13" fontWeight={on ? 600 : 400} fill={on ? '#16181D' : r < F ? '#3D4048' : '#6B6E76'}>
                Fold {r + 1}
              </text>
            )
          })}
          {roleCells.map((c) => (
            <rect key={`${c.x}-${c.y}`} x={c.x} y={c.y} width={CW} height="26" fill={c.f} opacity={c.o} />
          ))}
          {cellLabels.map((l) => (
            <text
              key={l.t}
              x={l.x}
              y={l.y}
              textAnchor="middle"
              fontSize="12"
              fontWeight="500"
              fill={l.f}
              stroke={l.h}
              strokeWidth="4"
              paintOrder="stroke"
              opacity={l.o}
            >
              {l.t}
            </text>
          ))}
          {Array.from({ length: NF }, (_, r) => (
            <rect
              key={'hit' + r}
              x="12"
              y={rowY(r) - 4}
              width="782"
              height="34"
              fill="transparent"
              style={{ cursor: 'pointer' }}
              onMouseEnter={() => setHoverF(r)}
              onMouseLeave={() => setHoverF(null)}
              onClick={() => pick(r)}
            >
              <title>{`Fold ${r + 1}: train d1–d${r + 3}, validate d${r + 4}, test d${r + 5} once`}</title>
            </rect>
          ))}
          {stamps.map((s) => (
            <g key={s.r} opacity={s.o}>
              <line x1={s.lx} y1={s.cy} x2="704" y2={s.cy} stroke={RED} strokeWidth="0.75" strokeDasharray="1.5 2.5" />
              <g transform={s.tf}>
                <rect x="-37" y="-10" width="74" height="20" fill="#FDFDFB" stroke={RED} strokeWidth="1.2" />
                <rect x="-34.5" y="-7.5" width="69" height="15" fill="none" stroke={RED} strokeWidth="0.5" />
                <text x="0" y="3.8" textAnchor="middle" className="svg-mono" fontSize="10.5" fontWeight="500" letterSpacing="0.08em" fill={RED}>
                  USED ONCE
                </text>
              </g>
            </g>
          ))}
          {TX.map((x, k) => {
            const role = roleOf(fr, k)
            const f = role === 'train' ? BLUE : role === 'val' ? '#8A8D94' : role === 'test' ? RED : '#FDFDFB'
            return <rect key={k} x={x - 2} y="386" width="4" height="14" fill={f} stroke={role === 'future' ? '#9C9EA4' : f} strokeWidth="0.75" />
          })}
          {stamps.map((_s, i) => (
            <circle key={i} cx={TX[i + 4]} cy="406" r="1.8" fill={RED} />
          ))}
          {RULES.map((d, i) => {
            const on = activeRule === i
            const any = activeRule < 0
            const y = 114 + 70 * i
            return (
              <g key={d.n}>
                <rect x="811" y={y - 15} width="2" height="58" fill={d.col} opacity={on ? 1 : 0} />
                <text x="824" y={y} className="svg-mono" fontSize="13" fill={on || any ? d.col : '#6B6E76'}>{d.n}</text>
                <text x="842" y={y} fontSize="14" fontWeight="600" fill={on || any ? '#16181D' : '#4A4D55'}>{d.t}</text>
                <text x="842" y={y + 19} fontSize="13" fill={on || any ? '#3D4048' : '#6B6E76'}>{d.l1}</text>
                <text x="842" y={y + 37} fontSize="13" fill={on || any ? '#3D4048' : '#6B6E76'}>{d.l2}</text>
              </g>
            )
          })}
          <text x="824" y="334" className="svg-kicker">
            {hold ? 'ALL 8 FOLDS COMPLETE' : `FOLD ${F + 1} OF 8 · TEST DAY d${F + 5}`}
          </text>
          {!hold ? (
            <>
              <rect x="824" y="347" width="10" height="10" fill={BLUE} />
              <text x="842" y="356" fontSize="12" fill="#4A4D55">train</text>
              <text x="896" y="356" className="svg-mono" fontSize="12" fill="#16181D">
                {`${YM[0]} … ${YM[F + 2]} (${F + 3} d)`}
              </text>
              <rect x="824" y="367" width="10" height="10" fill={HATCH} />
              <text x="842" y="376" fontSize="12" fill="#4A4D55">validate</text>
              <text x="896" y="376" className="svg-mono" fontSize="12" fill="#16181D">{YM[F + 3]}</text>
              <rect x="824" y="387" width="10" height="10" fill={RED} />
              <text x="842" y="396" fontSize="12" fill="#4A4D55">test</text>
              <text x="896" y="396" className="svg-mono" fontSize="12" fill="#16181D">{YM[F + 4]}</text>
            </>
          ) : (
            <>
              <text x="824" y="356" fontSize="13" fill="#3D4048">Test days d5–d12, each traded once</text>
              <text x="824" y="376" fontSize="13" fill="#3D4048">with frozen settings. Later folds</text>
              <text x="824" y="396" fontSize="13" fill="#3D4048">train and validate on them.</text>
            </>
          )}
        </svg>
      </div>
      <div className="fig-controls fig-controls-rule wf-controls">
        <div className="fig-note">
          <b className="strong">Walk-forward protocol as specified (SPEC §7).</b> Hover a fold to preview it, click to
          select; arrow keys step folds. Schematic: cells show data roles, not results.
        </div>
        <div
          role="group"
          aria-labelledby="wf-fold-label"
          className="wf-folds"
          onKeyDown={(e) => {
            if (e.key !== 'ArrowLeft' && e.key !== 'ArrowRight') return
            e.preventDefault()
            const cur = hold ? NF - 1 : F
            const nx = (cur + (e.key === 'ArrowRight' ? 1 : -1) + NF) % NF
            pick(nx)
            const btns = e.currentTarget.querySelectorAll<HTMLButtonElement>('.btn-num')
            btns[nx]?.focus()
          }}
        >
          <button
            type="button"
            className="btn btn-sq wf-play"
            aria-label={playing ? 'Pause the fold-by-fold animation' : 'Play the fold-by-fold animation'}
            onClick={() => setPlaying(!playing)}
          >
            {playing ? 'Pause' : 'Play'}
          </button>
          <span id="wf-fold-label" className="ctl-label">FOLD</span>
          {Array.from({ length: NF }, (_, r) => (
            <button
              key={r}
              type="button"
              className="btn btn-sq btn-num"
              aria-pressed={r === F}
              aria-label={`Show fold ${r + 1} of 8`}
              onClick={() => pick(r)}
            >
              {r + 1}
            </button>
          ))}
        </div>
      </div>
    </div>
  )
}
