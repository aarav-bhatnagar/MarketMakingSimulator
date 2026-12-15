import { memo, useCallback, useRef, useState } from 'react'
import { narrowAt, MIN_TEXT_CSS_PX, useElementWidth } from '../lib/canvas'
import { prefersReducedMotion, useInView, useTicker } from '../lib/motion'
import { C, useTheme } from '../lib/theme'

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

/** Phone layout: the grid and timeline (x < SPLIT) and the protocol column are two stacked SVGs. */
const SPLIT = 806

const StaticLayer = memo(function StaticLayer({ narrow, fs }: { narrow: boolean; fs: (n: number) => number }) {
  useTheme()
  return (
    <>
      {!narrow && (
        <>
          <text x={colX(0)} y="22" className="svg-mono" fontSize="12" fill={C.muted}>2024</text>
          <line x1={colX(0)} y1="30" x2={colX(0) + CW} y2="30" stroke={C.axis} />
          <text x={colX(1)} y="22" className="svg-mono" fontSize="12" fill={C.muted}>2025</text>
          <line x1={colX(1)} y1="30" x2={colX(ND - 1) + CW} y2="30" stroke={C.axis} />
          <text x="20" y="50" className="svg-kicker">MONTH</text>
          <text x="20" y="66" className="svg-kicker">DAY</text>
        </>
      )}
      {MON.map((m, k) => (
        <g key={k}>
          <text x={colX(k) + CW / 2} y={narrow ? 38 : 50} textAnchor="middle" className="svg-mono" fontSize={fs(13)} fill={C.ink2}>{narrow ? m[0] : m}</text>
          <text x={colX(k) + CW / 2} y={narrow ? 70 : 66} textAnchor="middle" className="svg-mono" fontSize={fs(11)} fill={C.muted}>{(narrow ? '' : 'd') + (k + 1)}</text>
        </g>
      ))}
      {Array.from({ length: NF * ND }, (_, i) => (
        <rect key={i} x={colX(i % ND)} y={rowY(Math.floor(i / ND))} width={CW} height="26" fill={C.paper} stroke={C.axis} />
      ))}
      {!narrow && <text x="20" y="390" className="svg-kicker">CALENDAR</text>}
      <text x="20" y="405" className="svg-kicker" style={{ fontSize: fs(12) }}>TIME</text>
      {TX.map((x, k) => (
        <line key={k} x1={colX(k) + CW / 2} y1="352" x2={x} y2="383" stroke={C.soft} strokeWidth="0.75" />
      ))}
      {TX.slice(0, -1).map((x, k) => (
        <line key={k} x1={x + 4} y1="393" x2={TX[k + 1] - 4} y2="393" stroke={C.neutral} strokeDasharray="2 3" />
      ))}
      <text x="136" y="422" className="svg-mono" fontSize={fs(11)} fill={C.ink3}>2024-12-01</text>
      <text x="672" y="422" textAnchor="end" className="svg-mono" fontSize={fs(11)} fill={C.ink3}>2025-11-01</text>
      {!narrow && (
        <>
          <text x="404" y="422" textAnchor="middle" fontSize="12" fill={C.ink2}>One day per month · ~30-day gaps unobserved · marks widened</text>
      <text x="404" y="440" textAnchor="middle" fontSize="12" fill={C.muted}>Each day is simulated on its own; bootstrap blocks never cross a day boundary.</text>
        </>
      )}
      <line x1="800" y1="14" x2="800" y2="440" stroke={C.rule} />
      <text x="824" y="24" className="svg-kicker">PROTOCOL · RUN PER SYMBOL</text>
      <rect x="824" y="37" width="14" height="14" fill={C.bid} />
      <text x="845" y="48" fontSize="13" fill={C.ink2}>Train</text>
      <rect x="950" y="37" width="14" height="14" fill={HATCH} />
      <text x="971" y="48" fontSize="13" fill={C.ink2}>Validate</text>
      <rect x="824" y="59" width="14" height="14" fill={C.ask} />
      <text x="845" y="70" fontSize="13" fill={C.ink2}>Test</text>
      <rect x="950.5" y="59.5" width="13" height="13" fill={C.paper} stroke={C.axis} />
      <text x="971" y="70" fontSize="13" fill={C.ink2}>Not yet seen</text>
      <line x1="824" y1="90" x2="1088" y2="90" stroke={C.rule} />
      <line x1="824" y1="312" x2="1088" y2="312" stroke={C.rule} />
      <rect x={colX(0) - 4} y="74" width={colX(3) + CW - colX(0) + 8} height={rowY(NF - 1) + 34 - 74} fill="none" stroke={C.amber} strokeWidth="1.2" strokeDasharray="5 3" />
      <text x={colX(0) - 2} y={narrow ? 372 : 366} fontSize={fs(11.5)} fontWeight="600" fill={C.amber} stroke={C.paper} strokeWidth="4" paintOrder="stroke" letterSpacing="0.04em">{narrow ? 'DEV DAYS d1–d4' : 'DEV DAYS d1–d4 · NEVER TESTED'}</text>
      <text x="824" y="420" fontSize="12" fontWeight="600" fill={C.amber}>Dev days d1–d4 (SPEC §7.1)</text>
      <text x="824" y="437" fontSize="12" fill={C.ink3}>All development happens here; never a test day.</text>
    </>
  )
})

const RULES = [
  { n: '1', t: 'Train only on the past', l1: 'Fit on d1 … d(i−2), an expanding', l2: 'window ending before validation.', col: 'bid' as const },
  { n: '2', t: 'Tune only on validation', l1: 'α, γ and hyperparameters set on', l2: 'd(i−1); AS gets the same search.', col: 'muted' as const },
  { n: '3', t: 'Test exactly once', l1: 'Traded once with settings frozen.', l2: 'Later folds may train on it.', col: 'ask' as const },
]

export default function WalkForward() {
  useTheme()
  const stageRef = useRef<HTMLDivElement>(null)
  const cssW = useElementWidth(stageRef)
  const narrow = narrowAt(cssW, 1100)
  const minFs = narrow ? (MIN_TEXT_CSS_PX * SPLIT) / cssW : 0
  const fs = useCallback((n: number) => Math.max(n, minFs), [minFs])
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
      roleCells.push({ x: colX(k), y: rowY(r), f: role === 'train' ? C.bid : role === 'val' ? HATCH : C.ask, o })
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
    cellLabels.push({ x: (colX(0) + colX(T - 2) + CW) / 2, y, t: 'train', f: C.paper, h: C.bid, o: appear(F, T - 2) })
    cellLabels.push({ x: colX(T - 1) + CW / 2, y, t: 'val', f: C.ink, h: C.soft, o: appear(F, T - 1) })
    cellLabels.push({ x: colX(T) + CW / 2, y, t: 'test', f: C.paper, h: C.ask, o: appear(F, T) })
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

  const body = (
    <>
          <defs>
            <pattern id="wfHatch" width="5" height="5" patternUnits="userSpaceOnUse" patternTransform="rotate(45)">
              <rect x="0" y="0" width="5" height="5" fill={C.soft} />
              <line x1="0" y1="0" x2="0" y2="5" stroke={C.muted} strokeWidth="1.3" />
            </pattern>
          </defs>
          {!hold && (
            <>
              <rect x="12" y={bandY} width="782" height="34" fill={C.band} />
              <rect x="12" y={bandY} width="2" height="34" fill={C.ink} />
            </>
          )}
          <StaticLayer narrow={narrow} fs={fs} />
          {Array.from({ length: NF }, (_, r) => {
            const on = r === F
            return (
              <text key={r} x="24" y={rowY(r) + 17.5} fontSize={fs(13)} fontWeight={on ? 600 : 400} fill={on ? C.ink : r < F ? C.ink2 : C.muted}>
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
              fontSize={fs(12)}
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
              <line x1={s.lx} y1={s.cy} x2="704" y2={s.cy} stroke={C.ask} strokeWidth="0.75" strokeDasharray="1.5 2.5" />
              <g transform={s.tf} display={narrow ? 'none' : undefined}>
                <rect x="-37" y="-10" width="74" height="20" fill={C.paper} stroke={C.ask} strokeWidth="1.2" />
                <rect x="-34.5" y="-7.5" width="69" height="15" fill="none" stroke={C.ask} strokeWidth="0.5" />
                <text x="0" y="3.8" textAnchor="middle" className="svg-mono" fontSize="10.5" fontWeight="500" letterSpacing="0.08em" fill={C.ask}>
                  USED ONCE
                </text>
              </g>
            </g>
          ))}
          {TX.map((x, k) => {
            const role = roleOf(fr, k)
            const f = role === 'train' ? C.bid : role === 'val' ? C.neutralD : role === 'test' ? C.ask : C.paper
            return <rect key={k} x={x - 2} y="386" width="4" height="14" fill={f} stroke={role === 'future' ? C.neutral : f} strokeWidth="0.75" />
          })}
          {stamps.map((_s, i) => (
            <circle key={i} cx={TX[i + 4]} cy="406" r="1.8" fill={C.ask} />
          ))}
          {RULES.map((d, i) => {
            const on = activeRule === i
            const any = activeRule < 0
            const y = 114 + 70 * i
            return (
              <g key={d.n}>
                <rect x="811" y={y - 15} width="2" height="58" fill={C[d.col]} opacity={on ? 1 : 0} />
                <text x="824" y={y} className="svg-mono" fontSize="13" fill={on || any ? C[d.col] : C.muted}>{d.n}</text>
                <text x="842" y={y} fontSize="14" fontWeight="600" fill={on || any ? C.ink : C.ink3}>{d.t}</text>
                <text x="842" y={y + 19} fontSize="13" fill={on || any ? C.ink2 : C.muted}>{d.l1}</text>
                <text x="842" y={y + 37} fontSize="13" fill={on || any ? C.ink2 : C.muted}>{d.l2}</text>
              </g>
            )
          })}
          <text x="824" y="334" className="svg-kicker">
            {hold ? 'ALL 8 FOLDS COMPLETE' : `FOLD ${F + 1} OF 8 · TEST DAY d${F + 5}`}
          </text>
          {!hold ? (
            <>
              <rect x="824" y="347" width="10" height="10" fill={C.bid} />
              <text x="842" y="356" fontSize="12" fill={C.ink3}>train</text>
              <text x="896" y="356" className="svg-mono" fontSize="12" fill={C.ink}>
                {`${YM[0]} … ${YM[F + 2]} (${F + 3} d)`}
              </text>
              <rect x="824" y="367" width="10" height="10" fill={HATCH} />
              <text x="842" y="376" fontSize="12" fill={C.ink3}>validate</text>
              <text x="896" y="376" className="svg-mono" fontSize="12" fill={C.ink}>{YM[F + 3]}</text>
              <rect x="824" y="387" width="10" height="10" fill={C.ask} />
              <text x="842" y="396" fontSize="12" fill={C.ink3}>test</text>
              <text x="896" y="396" className="svg-mono" fontSize="12" fill={C.ink}>{YM[F + 4]}</text>
            </>
          ) : (
            <>
              <text x="824" y="356" fontSize="13" fill={C.ink2}>Test days d5–d12, each traded once</text>
              <text x="824" y="376" fontSize="13" fill={C.ink2}>with frozen settings. Later folds</text>
              <text x="824" y="396" fontSize="13" fill={C.ink2}>train and validate on them.</text>
            </>
          )}
    </>
  )

  return (
    <div className="fig-wf" ref={root}>
      <div className="fig-stage" ref={stageRef}>
        <svg
          viewBox={narrow ? `0 0 ${SPLIT} 452` : '0 0 1100 452'}
          className="fig-svg"
          role="img"
          aria-label="Schematic of walk-forward validation. Twelve monthly days, December 2024 to November 2025, are columns; eight folds are rows. In each fold the earlier days train the model, the day before the test day is used only for tuning, and the test day is traded exactly once and stamped as used. A timeline below shows the days are one per month with unobserved gaps between them. Days d1 to d4 are development days and are never tested. This is a diagram of the protocol and shows no results."
        >
          {body}
        </svg>
        {narrow && (
          <svg viewBox={`${SPLIT} 0 ${1100 - SPLIT} 452`} className="fig-svg" aria-hidden="true">
            {body}
          </svg>
        )}
      </div>
      <div className="fig-panel">
        <p className="fig-note">
          <b className="strong">Walk-forward protocol as specified (SPEC §7).</b> Hover a fold to preview it, click to
          select; arrow keys step folds. Schematic: cells show data roles, not results.
        </p>
        <div className="ctl-grid">
          <span id="wf-fold-label" className="ctl-label">
            FOLD
          </span>
          <div
            role="group"
            aria-labelledby="wf-fold-label"
            className="btn-row"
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
          <span className="ctl-label" id="wf-anim">
            ANIMATION
          </span>
          <div className="btn-row" role="group" aria-labelledby="wf-anim">
            <button
              type="button"
              className="btn btn-sq btn-ghost"
              aria-label={playing ? 'Pause the fold-by-fold animation' : 'Play the fold-by-fold animation'}
              onClick={() => setPlaying(!playing)}
            >
              {playing ? 'Pause' : 'Play'}
            </button>
          </div>
        </div>
      </div>
    </div>
  )
}
