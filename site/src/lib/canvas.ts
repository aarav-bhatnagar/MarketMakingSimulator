import { useCallback, useEffect, useLayoutEffect, useRef } from 'react'

export const FONT = {
  serif: "'Newsreader Variable', Newsreader, Georgia, serif",
  sans: "Inter, system-ui, sans-serif",
  mono: "'IBM Plex Mono', ui-monospace, monospace",
}

export type DrawFn = (ctx: CanvasRenderingContext2D, timeMs: number) => void

export interface CanvasFigureOptions {
  /** Logical drawing size (the mockup's SVG viewBox). */
  width: number
  height: number
  /** Whether animation time advances. The loop also stops while off-screen. */
  running: boolean
  draw: DrawFn
  /** Starting animation time in ms (e.g. a static reduced-motion frame). */
  initialTime?: number
}

/**
 * One <canvas>, one requestAnimationFrame loop.
 * - Sized to its CSS width at devicePixelRatio; the draw function always works
 *   in the logical width x height coordinate space.
 * - Animation time accumulates only while running AND on screen, so figures
 *   resume where they stopped instead of jumping.
 * - When not running, the canvas is redrawn once on every React render
 *   (state changes) and on resize / font load.
 */
export function useCanvasFigure({ width, height, running, draw, initialTime = 0 }: CanvasFigureOptions) {
  const canvasRef = useRef<HTMLCanvasElement | null>(null)
  const drawRef = useRef(draw)
  const timeRef = useRef(initialTime)
  const visibleRef = useRef(false)
  const runningRef = useRef(running)
  const rafRef = useRef(0)
  const lastRef = useRef(0)
  const scaleRef = useRef(1)

  const loopRef = useRef<(now: number) => void>(() => {})

  // Latest props for the rAF loop; updated before the paint effect below runs.
  useLayoutEffect(() => {
    drawRef.current = draw
    runningRef.current = running
  })

  const paint = useCallback(() => {
    const c = canvasRef.current
    if (!c) return
    const ctx = c.getContext('2d')
    if (!ctx) return
    const s = scaleRef.current
    ctx.setTransform(s, 0, 0, s, 0, 0)
    ctx.clearRect(0, 0, width, height)
    drawRef.current(ctx, timeRef.current)
  }, [width, height])

  useEffect(() => {
    loopRef.current = (now: number) => {
      rafRef.current = 0
      if (!runningRef.current || !visibleRef.current) return
      if (lastRef.current) timeRef.current += Math.min(100, now - lastRef.current)
      lastRef.current = now
      paint()
      rafRef.current = requestAnimationFrame(loopRef.current)
    }
  }, [paint])

  const kick = useCallback(() => {
    if (rafRef.current || !runningRef.current || !visibleRef.current) return
    lastRef.current = 0
    rafRef.current = requestAnimationFrame((now) => loopRef.current(now))
  }, [])

  // resize + visibility + font loading
  useEffect(() => {
    const c = canvasRef.current
    if (!c) return
    const resize = () => {
      const cssW = c.clientWidth || width
      const dpr = Math.min(2.5, window.devicePixelRatio || 1)
      const pxW = Math.max(1, Math.round(cssW * dpr))
      const pxH = Math.max(1, Math.round((cssW * height * dpr) / width))
      if (c.width !== pxW || c.height !== pxH) {
        c.width = pxW
        c.height = pxH
      }
      scaleRef.current = pxW / width
      paint()
    }
    resize()
    const ro = typeof ResizeObserver !== 'undefined' ? new ResizeObserver(resize) : null
    ro?.observe(c)
    const io =
      typeof IntersectionObserver !== 'undefined'
        ? new IntersectionObserver((es) => {
            visibleRef.current = es[es.length - 1].isIntersecting
            if (visibleRef.current) kick()
          })
        : null
    if (io) io.observe(c)
    else visibleRef.current = true
    const fonts = document.fonts
    const onFonts = () => paint()
    fonts?.ready.then(onFonts)
    fonts?.addEventListener?.('loadingdone', onFonts)
    return () => {
      ro?.disconnect()
      io?.disconnect()
      fonts?.removeEventListener?.('loadingdone', onFonts)
      if (rafRef.current) cancelAnimationFrame(rafRef.current)
      rafRef.current = 0
    }
  }, [width, height, paint, kick])

  // start/stop with `running`; repaint on every render while idle
  useEffect(() => {
    if (running) kick()
    else paint()
  })

  const setTime = useCallback(
    (ms: number) => {
      timeRef.current = ms
      paint()
    },
    [paint],
  )

  return { canvasRef, timeRef, setTime, repaint: paint }
}

// ---------------------------------------------------------------- drawing helpers

/** Polygon from a flat [x0, y0, x1, y1, ...] list. */
export function polyPath(ctx: CanvasRenderingContext2D, pts: ArrayLike<number>, close = true) {
  ctx.beginPath()
  ctx.moveTo(pts[0], pts[1])
  for (let i = 2; i < pts.length; i += 2) ctx.lineTo(pts[i], pts[i + 1])
  if (close) ctx.closePath()
}

export function line(
  ctx: CanvasRenderingContext2D,
  x1: number,
  y1: number,
  x2: number,
  y2: number,
  stroke: string,
  width = 1,
  dash: number[] | null = null,
) {
  ctx.beginPath()
  ctx.moveTo(x1, y1)
  ctx.lineTo(x2, y2)
  ctx.strokeStyle = stroke
  ctx.lineWidth = width
  ctx.setLineDash(dash ?? [])
  ctx.stroke()
  if (dash) ctx.setLineDash([])
}

export interface TextOpts {
  size: number
  fill: string
  family?: string
  weight?: number | string
  anchor?: 'start' | 'middle' | 'end'
  /** letter-spacing in em, like the mockup's letter-spacing="0.06em" */
  ls?: number
  /** Opacity for this text only; the previous globalAlpha is restored afterwards. */
  alpha?: number
}

export function text(ctx: CanvasRenderingContext2D, s: string, x: number, y: number, o: TextOpts) {
  ctx.font = `${o.weight ?? 400} ${o.size}px ${o.family ?? FONT.sans}`
  ctx.fillStyle = o.fill
  ctx.textAlign = o.anchor === 'middle' ? 'center' : o.anchor === 'end' ? 'right' : 'left'
  ctx.textBaseline = 'alphabetic'
  const ls = o.ls ? `${(o.ls * o.size).toFixed(2)}px` : '0px'
  if ('letterSpacing' in ctx) (ctx as CanvasRenderingContext2D & { letterSpacing: string }).letterSpacing = ls
  const prev = ctx.globalAlpha
  if (o.alpha !== undefined) ctx.globalAlpha = o.alpha
  ctx.fillText(s, x, y)
  ctx.globalAlpha = prev
}
