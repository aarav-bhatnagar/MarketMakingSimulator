import { Suspense, useRef, type CSSProperties, type ReactNode } from 'react'
import { useNearViewport } from '../lib/motion'

interface FigureProps {
  id?: string
  n: number
  caption: ReactNode
  children: ReactNode
  /** Vertical padding (px) above / below, as in the mockup's figure blocks. */
  pad?: [number, number]
  /** One line on how to read the figure, for readers new to the subject. */
  howTo?: ReactNode
  /** The one-line takeaway. */
  takeaway?: ReactNode
}

/** A numbered figure: ruled frame, then a "Figure n." caption. */
export function Figure({ id, n, caption, children, pad = [36, 64], howTo, takeaway }: FigureProps) {
  return (
    <figure id={id} className="figure wrap" style={{ paddingTop: pad[0], paddingBottom: pad[1] }}>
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
