import { useEffect, useRef, useState, type ReactNode } from 'react'
import { Breakdown } from '../figures/Breakdown'
import { LineCompare } from '../figures/LineCompare'
import { RangeChart } from '../figures/RangeChart'
import { RunChart } from '../figures/RunChart'
import { useRange, useRun } from '../sim/client'
import { compare, explain, num, type Outcome } from '../sim/explain'
import { DEFAULTS, PARAM, type ParamKey, type Settings } from '../sim/params'
import { TRACE, TRACE_COLS, type DemoManifest } from '../sim/types'
import { ParamControl } from './ParamControl'
import { Term } from './Glossary'

interface Step {
  title: string
  idea: ReactNode
  task: string
  param: ParamKey
  /** Settings that differ from the defaults in this step. */
  fixed: Partial<Settings>
  /** The value the task asks for, also offered as a button. */
  goal: number
  watch: { label: string; get: (o: Outcome) => number; digits: number }
  view: 'price' | 'equity' | 'position' | { label: string; get: (o: Outcome) => number; digits?: number }
}

/** A guided sequence. Another exercise is another entry in this list. */
interface Exercise {
  id: string
  title: string
  steps: Step[]
}

const FREE = { maker_bps: 0 }
const fills = { label: 'Fills', get: (o: Outcome) => o.summary.fills, digits: 0 }

const EXERCISES: Exercise[] = [
  {
    id: 'make-a-market',
    title: 'Make a market in seven steps',
    steps: [
      {
        title: 'Buy a little below, sell a little above',
        idea: (
          <>
            A market maker keeps one offer to buy just below the price (the <Term k="bidask">bid</Term>) and one to sell just above it (the
            ask), and earns the gap when both are taken.
          </>
        ),
        task: 'Make the orders five times larger and see which parts of the result grow.',
        param: 'order_notional',
        fixed: FREE,
        goal: 5000,
        watch: { label: 'Value traded', get: (o) => o.traded, digits: 0 },
        view: 'price',
      },
      {
        title: 'Further out: a better price, fewer trades',
        idea: 'A wider quote earns more on each trade, but the price reaches it less often.',
        task: 'Move each quote 0.3 bp (0.003%) further out and count the fills.',
        param: 'extra_half_spread_bps',
        fixed: FREE,
        goal: 0.3,
        watch: fills,
        view: 'price',
      },
      {
        title: 'The exchange charges for every fill',
        idea: (
          <>
            A <Term k="maker">maker fee</Term> is paid on each trade, whether or not the trade made money.
          </>
        ),
        task: 'Raise the fee from zero to the real 2 bp and compare it with the spread earned.',
        param: 'maker_bps',
        fixed: FREE,
        goal: 2,
        watch: fills,
        view: 'equity',
      },
      {
        title: 'What you hold can lose value',
        idea: (
          <>
            When more people sell to us than buy from us, we are left with an <Term k="inventory">inventory</Term> whose price can fall.
          </>
        ),
        task: 'Raise the risk aversion γ, which shifts both quotes to trade the position away, and watch it shrink.',
        param: 'gamma',
        fixed: FREE,
        goal: 1e-2,
        watch: { label: 'Average position, orders', get: (o) => o.avg_position, digits: 2 },
        view: 'position',
      },
      {
        title: 'Orders arrive late',
        idea: 'By the time a quote reaches the exchange the price may have passed it, and the exchange refuses it.',
        task: 'Raise the delay to half a second and count the refused quotes.',
        param: 'latency_us',
        fixed: FREE,
        goal: 500000,
        watch: { label: 'Quotes refused', get: (o) => o.summary.rej_post_only, digits: 0 },
        view: { label: 'Quotes refused on arrival', get: (o) => o.summary.rej_post_only },
      },
      {
        title: 'A quote waits its turn',
        idea: (
          <>
            Orders at one price are filled in order of arrival (<Term k="queue">queue priority</Term>), and the data does not show where in
            the queue others gave up.
          </>
        ),
        task: 'Compare the cautious assumption (they were behind us) with the hopeful one (they were ahead).',
        param: 'cancel_model',
        fixed: { ...FREE, cancel_model: 1 },
        goal: 2,
        watch: fills,
        view: { ...fills },
      },
      {
        title: 'A forecast moves the quotes out of the way',
        idea: 'On this market, by construction, more size waiting to buy than to sell makes a rise more likely, so a forecast can shift both quotes early.',
        task: 'Give the forecast its full weight, α = 1, then go to 3, and compare the inventory result with the number of quotes sent.',
        param: 'alpha',
        fixed: FREE,
        goal: 1,
        watch: { label: 'Quotes sent', get: (o) => o.summary.quotes_placed, digits: 0 },
        view: { label: 'Inventory result', get: (o) => o.summary.inventory_pnl, digits: 1 },
      },
    ],
  },
]

const settingsOf = (s: Step, v?: number): Settings => ({ ...DEFAULTS, ...s.fixed, ...(v === undefined ? {} : { [s.param]: v }) })

function StepPanel({ step, manifest, on }: { step: Step; manifest: DemoManifest; on: boolean }) {
  const start = settingsOf(step)
  const [value, setValue] = useState(start[step.param])
  const s = settingsOf(step, value)
  const { runs, error } = useRun(s, manifest.warmup_min, on)
  const ranged = typeof step.view === 'object'
  const range = useRange(step.param, start, manifest.warmup_min, on && ranged)
  const p = PARAM[step.param]
  const touched = value !== start[step.param]
  const now = runs?.now
  const prev = runs?.prev ?? null
  return (
    <div className="step-body">
      <div className="step-do">
        <p className="step-idea">{step.idea}</p>
        <p className="step-task">{step.task}</p>
        <ParamControl param={step.param} value={value} onChange={setValue} />
        <div className="btn-row">
          <button type="button" className="btn" disabled={value === step.goal} onClick={() => setValue(step.goal)}>
            Set {p.sym ? `${p.sym} ` : ''}to {p.show(step.goal)}
          </button>
          <button type="button" className="btn" disabled={!touched} onClick={() => setValue(start[step.param])}>
            Back to {p.show(start[step.param])}
          </button>
        </div>
        {now && (
          <div className="step-out" role="status">
            <div className="step-watch">
              <span>{step.watch.label}</span>
              <b>{num(step.watch.get(now), step.watch.digits)}</b>
              <span>before: {prev ? num(step.watch.get(prev), step.watch.digits) : '–'}</span>
            </div>
            <p className="step-why">{prev ? compare(now, prev) : explain(now).lines[0]}</p>
            <Breakdown now={now.summary} prev={prev?.summary ?? null} />
          </div>
        )}
      </div>
      <div className="step-view">
        {error ? (
          <p role="alert">The run failed: {error}.</p>
        ) : !now ? (
          <div className="fig-placeholder step-wait">Running…</div>
        ) : typeof step.view === 'object' ? (
          <RangeChart param={step.param} points={range} at={value} label={step.view.label} get={step.view.get} digits={step.view.digits} height={370} />
        ) : step.view === 'price' ? (
          <RunChart result={now} manifest={manifest} priceOnly />
        ) : step.view === 'equity' ? (
          <LineCompare now={now} prev={prev} label="Net result during the run" digits={1} get={(r, i) => r.trace[i * TRACE_COLS + TRACE.equity]} />
        ) : (
          <LineCompare
            now={now}
            prev={prev}
            label="Position, in orders (above zero: bought more than sold)"
            digits={1}
            get={(r, i) => r.trace[i * TRACE_COLS + TRACE.position_lots] / r.summary.order_size_lots}
          />
        )}
        <p className="figure-caption">
          {typeof step.view === 'object'
            ? `Each point is a full run of the engine in your browser. `
            : step.view === 'price'
              ? 'Triangles mark our fills. Move the slider below the chart to look further on. '
              : ''}
          Synthetic market, 10 minutes of quoting, {s.maker_bps === 0 ? 'no maker fee' : `maker fee ${PARAM.maker_bps.show(s.maker_bps)}`}; other
          settings at their defaults.
        </p>
      </div>
    </div>
  )
}

export function Guide({ manifest, on }: { manifest: DemoManifest; on: boolean }) {
  const ex = EXERCISES[0]
  // A link to #step-6 opens that step.
  const [k, setK] = useState(() => Math.max(0, Math.min(ex.steps.length, Number(/^#step-(\d)$/.exec(location.hash)?.[1] ?? 1)) - 1))
  const title = useRef<HTMLHeadingElement>(null)
  const moved = useRef(false)
  useEffect(() => {
    if (moved.current) title.current?.focus({ preventScroll: true })
  }, [k])
  const go = (i: number) => {
    moved.current = true
    setK(i)
    const top = document.getElementById(ex.id)
    if (top && top.getBoundingClientRect().top < 0) top.scrollIntoView({ block: 'start' })
  }
  const step = ex.steps[k]
  return (
    <section id={ex.id} aria-labelledby="guide-h">
      <h2 id="guide-h" className="sr">
        {ex.title}
      </h2>
      <ol className="step-nav" aria-label={ex.title}>
        {ex.steps.map((s, i) => (
          <li key={s.title}>
            <button type="button" aria-current={i === k ? 'step' : undefined} aria-label={`Step ${i + 1}: ${s.title}`} onClick={() => go(i)}>
              <span aria-hidden="true">{i + 1}</span>
              <i aria-hidden="true">{PARAM[s.param].name}</i>
            </button>
          </li>
        ))}
      </ol>
      <div className="step">
        <h3 ref={title} tabIndex={-1}>
          {step.title}
        </h3>
        <StepPanel key={k} step={step} manifest={manifest} on={on} />
        <div className="step-foot">
          <button type="button" className="btn" disabled={k === 0} onClick={() => go(k - 1)}>
            Back
          </button>
          {k < ex.steps.length - 1 ? (
            <button type="button" className="btn btn-main" onClick={() => go(k + 1)}>
              Next: {PARAM[ex.steps[k + 1].param].name.toLowerCase()}
            </button>
          ) : (
            <a className="btn btn-main" href="#lab">
              Now combine them in the lab
            </a>
          )}
        </div>
      </div>
    </section>
  )
}
