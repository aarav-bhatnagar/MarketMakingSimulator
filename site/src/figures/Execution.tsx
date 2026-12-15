// Two small diagrams of the execution rules (SPEC §5), drawn in HTML so they reflow.

/** Life of one quote on the exchange clock; widths are schematic. */
export function OrderLife() {
  const seg = [
    { k: 'In flight', d: '5 ms', c: 'ol-wait', g: 2 },
    { k: 'Resting in the queue', d: 'fills once the volume ahead has gone', c: 'ol-live', g: 5 },
    { k: 'Cancel in flight', d: '5 ms, still fillable', c: 'ol-risk', g: 2.6 },
    { k: 'Gone', d: '', c: 'ol-wait', g: 1.2 },
  ]
  return (
    <div className="ol" role="img" aria-label="Life of one quote: the order is in flight for 5 milliseconds, then rests in the queue; after a cancel is sent the order can still be filled for another 5 milliseconds until the cancel arrives.">
      {seg.map((s) => (
        <div key={s.k} className={s.c} style={{ flexGrow: s.g }}>
          <b>{s.k}</b>
          <span>{s.d}</span>
        </div>
      ))}
    </div>
  )
}

const ROWS = [
  { name: 'Front', note: 'optimistic', ahead: 5, behind: 10 },
  { name: 'Uniform', note: 'default', ahead: 7.5, behind: 7.5 },
  { name: 'Back', note: 'pessimistic', ahead: 10, behind: 5 },
]

/** The unit-test case of SPEC §5: 10 lots ahead, 10 behind, 5 lots cancelled. */
export function CancelModels() {
  const bar = (n: number, cls: string) =>
    Array.from({ length: 10 }, (_, i) => {
      const left = Math.min(1, Math.max(0, n - i))
      return (
        <i key={i} className="cm-cell">
          <i className={cls} style={{ width: `${left * 100}%` }} />
        </i>
      )
    })
  return (
    <div className="cm">
      {ROWS.map((r) => (
        <div key={r.name} className="cm-row">
          <div className="cm-name">
            <b>{r.name}</b> <span>{r.note}</span>
          </div>
          <div className="cm-bar" aria-hidden="true">
            <span className="cm-side cm-ahead">{bar(r.ahead, 'cm-on')}</span>
            <span className="cm-us">us</span>
            <span className="cm-side">{bar(r.behind, 'cm-off')}</span>
          </div>
          <div className="cm-n">
            <b className="mono">{r.ahead}</b> lots ahead
          </div>
        </div>
      ))}
    </div>
  )
}
