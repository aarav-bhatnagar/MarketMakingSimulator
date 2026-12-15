import { Suspense, useRef, type CSSProperties, type ReactNode } from 'react'
import { useNearViewport } from '../lib/motion'

interface FigureProps {
  id?: string
  n: number
  caption: ReactNode
  children: ReactNode
  /** Optional subsection number and heading set above the figure (e.g. "5.1"). */
  sub?: { n: string; title: string }
  /** Lead text that introduces the figure; one or more <p>. */
  lead?: ReactNode
  /** One line on how to read the figure, for readers new to the subject. */
  howTo?: ReactNode
  /** The one-line takeaway. */
  takeaway?: ReactNode
}

/**
 * One figure block: lead text, then the ruled frame (figure + its controls),
 * then "How to read it", the takeaway and the "Figure n." caption. All spacing
 * comes from the scale in index.css.
 */
export function Figure({ id, n, caption, children, sub, lead, howTo, takeaway }: FigureProps) {
  const hid = sub ? `fig-${n}-h` : undefined
  return (
    <div id={id} className="fig-block wrap" role={sub ? 'region' : undefined} aria-labelledby={hid}>
      {(sub || lead) && (
        <div className="fig-lead">
          {sub && (
            <h3 id={hid} className="sub-h">
              <span className="sub-n">{sub.n}</span> {sub.title}
            </h3>
          )}
          {lead}
        </div>
      )}
      <figure className="figure">
        <div className="figure-frame">{children}</div>
        {(howTo || takeaway) && (
          <div className="fig-howto">
            {howTo && (
              <p>
                <b>How to read it.</b> {howTo}
              </p>
            )}
            {takeaway && (
              <p>
                <b>Takeaway.</b> {takeaway}
              </p>
            )}
          </div>
        )}
        <figcaption className="figure-caption">
          <b>Figure {n}.</b> {caption}
        </figcaption>
      </figure>
    </div>
  )
}
interface LazyProps {
  /** An element of a React.lazy component; its chunk loads when first rendered. */
  children: ReactNode
  /** Approximate aspect ratio (w / h) of the rendered figure, to reserve space. */
  ratio: number
  label: string
}

/**
 * Mounts a lazily-imported figure only when it comes within ~1200 px of the
 * viewport, so its code chunk is not fetched (or its simulation built) until
 * the reader is about to see it. Space is reserved to avoid layout shift.
 */
export function LazyFigure({ children, ratio, label }: LazyProps) {
  const ref = useRef<HTMLDivElement>(null)
  const near = useNearViewport(ref, '1200px 0px')
  const ph: CSSProperties = { aspectRatio: String(ratio) }
  const placeholder = (
    <div className="fig-placeholder" style={ph} role="img" aria-label={`${label} (loading)`}>
      <span>Loading figure…</span>
    </div>
  )
  return <div ref={ref}>{near ? <Suspense fallback={placeholder}>{children}</Suspense> : placeholder}</div>
}
