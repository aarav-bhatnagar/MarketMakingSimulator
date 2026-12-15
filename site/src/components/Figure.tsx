import { Suspense, useRef, type CSSProperties, type ReactNode } from 'react'
import { useNearViewport } from '../lib/motion'

interface FigureProps {
  /** Figure number: 1-7 on the overview, "2.1" style on the detail pages. */
  n: number | string
  caption: ReactNode
  children: ReactNode
  /** Marks a figure that does not show project data or results. */
  illustrative?: boolean
  /** Another label, such as the stage of the data. */
  tag?: string
}

/** One figure: the drawing with its controls, then a one-line numbered caption. */
export function Figure({ n, caption, children, illustrative, tag = illustrative ? 'Illustrative' : undefined }: FigureProps) {
  return (
    <figure className="figure" id={`fig-${String(n).replace('.', '-')}`}>
      <div className="figure-frame">{children}</div>
      <figcaption className="figure-caption">
        <b>Figure {n}.</b> {tag && <span className="tag">{tag}</span>} {caption}
      </figcaption>
    </figure>
  )
}

interface LazyProps {
  /** An element of a React.lazy component; its chunk loads when first rendered. */
  children: ReactNode
  /** Approximate aspect ratio (w / h) of the rendered figure, to reserve space. */
  ratio: number
  label: string
  className?: string
}

/**
 * Mounts a lazily-imported figure only when it comes within ~900 px of the
 * viewport, so its code chunk is not fetched (or its simulation built) until
 * the reader is about to see it. Space is reserved to avoid layout shift.
 */
export function LazyFigure({ children, ratio, label, className }: LazyProps) {
  const ref = useRef<HTMLDivElement>(null)
  const near = useNearViewport(ref, '900px 0px')
  const ph: CSSProperties = { aspectRatio: String(ratio) }
  const placeholder = (
    <div className={`fig-placeholder ${className ?? ''}`} style={ph} role="img" aria-label={`${label} (loading)`}>
      <span>Loading figure…</span>
    </div>
  )
  return <div ref={ref}>{near ? <Suspense fallback={placeholder}>{children}</Suspense> : placeholder}</div>
}
