import { useState } from 'react'
import { ParamControl } from '../components/ParamControl'
import { useTheme } from '../lib/theme'
import { pageHref } from '../lib/site'
import { autoStart, useRun } from '../sim/client'
import { PARTS, explain, num } from '../sim/explain'
import { DEFAULTS, PARAM, same, toQuery, type ParamKey } from '../sim/params'
import type { DemoManifest, SimSummary } from '../sim/types'
import { RunChart } from './RunChart'

// The compact simulator of the overview: five settings, the accounting and the chart. The
// Simulator page has all eight, the guided steps and the explanations.

const SHOWN: ParamKey[] = ['extra_half_spread_bps', 'maker_bps', 'gamma', 'latency_us', 'alpha']

/** The first four add up to the net result. */
const TILES: { k: string; f: (s: SimSummary) => number; strong?: boolean }[] = [
  ...PARTS.map((p) => ({ k: p.name, f: p.get })),
  { k: 'Net result', f: (s) => s.pnl_net, strong: true },
]

export function ChecksFailed({ s }: { s: SimSummary }) {
  return s.ledger_ok && s.engine_ok && s.qmax_ok ? null : (
    <p role="alert">An internal accounting check failed in this run, so its numbers should not be used.</p>
  )
}

export function StartButton({ manifest, onStart }: { manifest: DemoManifest; onStart: () => void }) {
  const size = ((manifest.files['slice.bin.gz'].bytes + manifest.files['signal.bin.gz'].bytes + 1.4e5) / 1e6).toFixed(1)
  return (
    <button type="button" className="btn" onClick={onStart}>
      Load the engine and its market ({size} MB)
    </button>
  )
}

export default function SimRunner({ manifest }: { manifest: DemoManifest }) {
  useTheme()
  const [p, setP] = useState(DEFAULTS)
  const [on, setOn] = useState(autoStart)
  const { runs, error } = useRun(p, manifest.warmup_min, on)
  const now = runs?.now
  const reading = now && explain(now)
  const isBase = same(p, DEFAULTS)

  return (
    <div className="sim">
      <div className="sim-controls">
        {SHOWN.map((k) => (
          <ParamControl key={k} param={k} value={p[k]} onChange={(v) => setP((o) => ({ ...o, [k]: v }))}>
            <span className="sim-short">{PARAM[k].short}</span>
          </ParamControl>
        ))}
        <div className="sim-foot">
          <a className="btn btn-main" href={pageHref('simulator', toQuery(p) + (isBase ? '' : '#lab'))}>
            {isBase ? 'Learn it step by step' : 'Open in the full lab'}
          </a>
          <button type="button" className="btn" disabled={isBase} onClick={() => setP(DEFAULTS)}>
            Reset
          </button>
        </div>
      </div>
      <div className="sim-results">
        {now && reading ? (
          <>
            <p className="reading-head" role="status">
              {reading.head} <span>{reading.lines[0]}</span>
            </p>
            <dl className="sim-tiles">
              {TILES.map((t) => (
                <div key={t.k} className={t.strong ? 'strong' : undefined}>
                  <dt>{t.k}</dt>
                  <dd>{num(t.f(now.summary), 1, true)}</dd>
                  <dd className="sim-was">{isBase ? '\u00a0' : `default ${num(t.f(runs.first.summary), 1, true)}`}</dd>
                </div>
              ))}
            </dl>
            <RunChart result={now} manifest={manifest} />
            <ChecksFailed s={now.summary} />
          </>
        ) : (
          <div className="fig-placeholder sim-empty">{on ? <span>{error ? `The run failed: ${error}.` : 'Running…'}</span> : <StartButton manifest={manifest} onStart={() => setOn(true)} />}</div>
        )}
      </div>
    </div>
  )
}
