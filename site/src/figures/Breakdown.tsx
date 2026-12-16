import type { CSSProperties } from 'react'
import { Term, type TermKey } from '../components/Glossary'
import { PARTS, num, type PartKey } from '../sim/explain'
import type { SimSummary } from '../sim/types'

const TERM: Record<PartKey, TermKey> = { spread: 'spreadEarned', inventory: 'inventoryResult', fees: 'maker', closing: 'closing' }

/** The net result split into its four parts; a thin mark shows the run before. */
export function Breakdown({ now, prev }: { now: SimSummary; prev: SimSummary | null }) {
  const rows = [
    ...PARTS.map((p) => ({ key: p.key as string, name: <Term k={TERM[p.key]}>{p.name}</Term>, v: p.get(now), was: prev && p.get(prev) })),
    { key: 'net', name: 'Net result', v: now.pnl_net, was: prev && prev.pnl_net },
  ]
  const all = rows.flatMap((r) => [r.v, r.was ?? 0])
  const lo = Math.min(0, ...all)
  const hi = Math.max(0, ...all)
  const span = hi - lo || 1
  const x = (v: number) => `${(100 * (v - lo)) / span}%`
  return (
    <div className="bd">
      <div className="bd-row bd-head" aria-hidden="true">
        <span />
        <span />
        <span>This run</span>
        <span>Before</span>
      </div>
      <dl>
        {rows.map((r) => (
          <div key={r.key} className={`bd-row${r.key === 'net' ? ' bd-net' : ''}`}>
            <dt>{r.name}</dt>
            <dd className="bd-track" aria-hidden="true">
              <i className="bd-zero" style={{ left: x(0) }} />
              <i
                className="bd-bar"
                style={{ left: x(Math.min(0, r.v)), width: `${(100 * Math.abs(r.v)) / span}%`, background: r.v < 0 ? 'var(--ask)' : 'var(--bid)' } as CSSProperties}
              />
              {r.was !== null && <i className="bd-was" style={{ left: x(r.was) }} />}
            </dd>
            <dd className="bd-v">{num(r.v, 1, true)}</dd>
            <dd className="bd-v bd-old">
              {r.was === null ? (
                '–'
              ) : (
                <>
                  <span className="sr">before: </span>
                  {num(r.was, 1, true)}
                </>
              )}
            </dd>
          </div>
        ))}
      </dl>
    </div>
  )
}
