import type { ReactNode } from 'react'
import type { Tip } from '../lib/orbit'

/** HTML tooltip over a canvas; (x, y) are logical canvas coordinates. */
export function CanvasTip({
  tip,
  width,
  height,
  toPercent,
}: {
  tip: Tip | null
  width: number
  height: number
  /** Mapping for stacked phone layouts (from useCanvasFigure). */
  toPercent?: (x: number, y: number) => { left: number; top: number }
}) {
  if (!tip) return null
  const pos = toPercent ? toPercent(tip.x, tip.y) : { left: (100 * tip.x) / width, top: (100 * tip.y) / height }
  const { left, top } = pos
  const flip = left > 62
  const below = top < 22
  return (
    <div
      className={`ctip${flip ? ' ctip-left' : ''}${below ? ' ctip-below' : ''}`}
      style={{ left: `${left}%`, top: `${top}%` }}
      role="status"
      aria-live="polite"
    >
      <div className="ctip-title">{tip.title}</div>
      {tip.lines.map((l) => (
        <div key={l}>{l}</div>
      ))}
    </div>
  )
}

/** Reset-view button and the gesture hint shared by the 3-D figures. */
export function ViewControls({
  moved,
  onReset,
  extra,
}: {
  moved: boolean
  onReset: () => void
  extra?: ReactNode
}) {
  return (
    <div className="view-ctl">
      <button type="button" className="btn btn-sq" onClick={onReset} disabled={!moved} aria-label="Reset the 3-D view">
        Reset view
      </button>
      <span className="view-hint">
        Drag to rotate · pinch, or click then scroll, to zoom · arrow keys and +/− when focused
        {extra}
      </span>
    </div>
  )
}
