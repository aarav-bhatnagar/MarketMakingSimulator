import { useId, type ReactNode } from 'react'
import { DEFAULTS, PARAM, type ParamKey } from '../sim/params'

/** A slider over the grid of one setting, or buttons for the cancel model. */
export function ParamControl({ param, value, onChange, children }: {
  param: ParamKey
  value: number
  onChange: (v: number) => void
  /** Below the control, for example its explanation. */
  children?: ReactNode
}) {
  const id = useId()
  const p = PARAM[param]
  const i = p.grid.indexOf(value)
  const name = (
    <>
      {p.name} {p.sym && <span className="mono ink">{p.sym}</span>}
    </>
  )
  if (param === 'cancel_model')
    return (
      <div className="sim-slider sim-choice">
        <span id={id}>{name}</span>
        <div className="seg-group" role="group" aria-labelledby={id}>
          {p.grid.map((v) => (
            <button key={v} type="button" className="btn btn-seg" aria-pressed={v === value} onClick={() => onChange(v)}>
              {p.show(v)}
            </button>
          ))}
        </div>
        {children}
      </div>
    )
  return (
    <div className="sim-slider">
      <label htmlFor={id}>{name}</label>
      <output htmlFor={id} className="mono qx-val">{p.show(value)}</output>
      <input
        id={id}
        className="range"
        type="range"
        min={0}
        max={p.grid.length - 1}
        step={1}
        value={i < 0 ? 0 : i}
        aria-valuetext={p.show(value)}
        onChange={(e) => onChange(p.grid[Number(e.target.value)])}
      />
      {children}
    </div>
  )
}

/** What a setting is, what raising it did, and the trade-off. A <details>, so it works with mouse, touch and keys. */
export function ParamNote({ param, open, onToggle }: { param: ParamKey; open: boolean; onToggle: (open: boolean) => void }) {
  const p = PARAM[param]
  return (
    <details className="pnote" open={open} onToggle={(e) => e.currentTarget.open !== open && onToggle(e.currentTarget.open)}>
      <summary>
        About<span className="sr"> {p.name.toLowerCase()}</span>
      </summary>
      <p>{p.what}</p>
      <dl>
        <dt>{param === 'cancel_model' ? 'Changing it' : 'Raising it'}</dt>
        <dd>{p.effect}</dd>
        <dt>Trade-off</dt>
        <dd>{p.tradeoff}</dd>
        <dt>Unit</dt>
        <dd>{p.unit}</dd>
        <dt>Default</dt>
        <dd>{p.show(DEFAULTS[param])}</dd>
      </dl>
    </details>
  )
}
