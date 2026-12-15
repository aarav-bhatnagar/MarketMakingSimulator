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
  const flip = left > 50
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

/** Gesture hint shared by the 3-D figures; the reset button appears once the view has moved. */
export function ViewControls({ moved, onReset }: { moved: boolean; onReset: () => void }) {
  return moved ? (
    <button type="button" className="btn" onClick={onReset}>
      Reset view
    </button>
  ) : (
    <span className="view-hint" title="Arrow keys also rotate; + and − zoom a focused figure">
      Drag to rotate
    </span>
  )
}
