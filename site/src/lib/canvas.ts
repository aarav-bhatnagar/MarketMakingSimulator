import { useCallback, useEffect, useLayoutEffect, useRef, useState } from 'react'
import { subscribeTheme } from './theme'

export const FONT = {
  serif: "'Newsreader Variable', Newsreader, Georgia, serif",
  sans: "Inter, system-ui, sans-serif",
  mono: "'IBM Plex Mono', ui-monospace, monospace",
}

/** Smallest on-screen size (CSS px) of canvas text. */
export const MIN_TEXT_CSS_PX = 11
/** Below this CSS-px-per-logical-unit scale a figure is "narrow": minor labels drop. */
const NARROW_SCALE = 0.62

/** CSS px per logical unit of the canvas being painted (set by paint()). */
let paintScale = 1
/** True while painting a figure in its stacked phone layout. */
let paintStacked = false

/** True while painting a figure squeezed onto a narrow (phone) screen. */
export function isNarrow() {
  return paintStacked || paintScale < NARROW_SCALE
}

/**
 * Logical font size that renders at least MIN_TEXT_CSS_PX on screen. At the
 * full desktop width (scale ~1) this returns `size` unchanged.
 */
export function fitSize(size: number) {
  return Math.max(size, MIN_TEXT_CSS_PX / paintScale)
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
  /**
   * Phone layout: on narrow screens the figure is cut into these regions of
   * the logical drawing, stacked top to bottom at `stackWidth`, so each panel
   * is drawn larger and its labels stay legible. Pointer and tooltip
   * coordinates are mapped back through `toLogical` / `toPercent`.
   */
  stack?: { width: number; panels: Panel[] }
}

/** A region of the logical drawing; `maxScale` caps how much it is enlarged. */
export interface Panel {
  x: number
  y: number
  w: number
  h: number
  maxScale?: number
}

interface Placed {
  src: Panel
  s: number
  dx: number
  dy: number
}

interface Layout {
  w: number
  h: number
  placed: Placed[] | null
}

const STACK_GAP = 14

function stackLayout(stack: { width: number; panels: Panel[] }): Layout {
  let y = 0
  const placed = stack.panels.map((p, i) => {
    const s = Math.min(stack.width / p.w, p.maxScale ?? 1.5)
    if (i) y += STACK_GAP
    const r = { src: p, s, dx: 0, dy: y }
    y += p.h * s
    return r
  })
  return { w: stack.width, h: y, placed }
}

let panelIndex = 0
/** Index of the stacked panel being drawn (0 when not stacked). Side effects such as hit-testing should run once. */
export function currentPanel() {
  return panelIndex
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
export function useCanvasFigure({ width, height, running, draw, initialTime = 0, stack }: CanvasFigureOptions) {
  const canvasRef = useRef<HTMLCanvasElement | null>(null)
  const drawRef = useRef(draw)
  const timeRef = useRef(initialTime)
  const visibleRef = useRef(false)
  const runningRef = useRef(running)
  const rafRef = useRef(0)
  const lastRef = useRef(0)
  const scaleRef = useRef(1)
  const full: Layout = { w: width, h: height, placed: null }
  const layoutRef = useRef<Layout>(full)
  const stackRef = useRef(stack)

  const loopRef = useRef<(now: number) => void>(() => {})

  // Latest props for the rAF loop; updated before the paint effect below runs.
  useLayoutEffect(() => {
    drawRef.current = draw
    runningRef.current = running
    stackRef.current = stack
  })

  const paint = useCallback(() => {
    const c = canvasRef.current
    if (!c) return
    const ctx = c.getContext('2d')
    if (!ctx) return
    const s = scaleRef.current
    const L = layoutRef.current
    const css = (c.clientWidth || L.w) / L.w
    paintStacked = !!L.placed
    if (!L.placed) {
      paintScale = css
      panelIndex = 0
      ctx.setTransform(s, 0, 0, s, 0, 0)
      ctx.clearRect(0, 0, width, height)
      drawRef.current(ctx, timeRef.current)
      return
    }
    ctx.setTransform(1, 0, 0, 1, 0, 0)
    ctx.clearRect(0, 0, c.width, c.height)
    L.placed.forEach((p, i) => {
      const k = s * p.s
      panelIndex = i
      paintScale = css * p.s
      ctx.save()
      ctx.setTransform(k, 0, 0, k, s * (p.dx - p.src.x * p.s), s * (p.dy - p.src.y * p.s))
      ctx.beginPath()
      ctx.rect(p.src.x, p.src.y, p.src.w, p.src.h)
      ctx.clip()
      drawRef.current(ctx, timeRef.current)
      ctx.restore()
    })
    panelIndex = 0
    paintScale = css
    paintStacked = false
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
      const st = stackRef.current
      const L = st && cssW / width < NARROW_SCALE ? stackLayout(st) : { w: width, h: height, placed: null }
      layoutRef.current = L
      const ar = `${L.w} / ${Math.round(L.h)}`
      if (c.style.aspectRatio !== ar) c.style.aspectRatio = ar
      const dpr = Math.min(2.5, window.devicePixelRatio || 1)
      const pxW = Math.max(1, Math.round(cssW * dpr))
      const pxH = Math.max(1, Math.round((cssW * L.h * dpr) / L.w))
      if (c.width !== pxW || c.height !== pxH) {
        c.width = pxW
        c.height = pxH
      }
      scaleRef.current = pxW / L.w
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
    const unTheme = subscribeTheme(paint)
    return () => {
      unTheme()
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

  /** Client (pointer) coordinates to the figure's logical coordinates. */
  const toLogical = useCallback((clientX: number, clientY: number) => {
    const c = canvasRef.current
    const L = layoutRef.current
    if (!c) return { x: 0, y: 0 }
    const r = c.getBoundingClientRect()
    const k = L.w / (r.width || 1)
    const x = (clientX - r.left) * k
    const y = (clientY - r.top) * k
    if (!L.placed) return { x, y }
    for (const p of L.placed) {
      if (y >= p.dy && y <= p.dy + p.src.h * p.s) return { x: p.src.x + (x - p.dx) / p.s, y: p.src.y + (y - p.dy) / p.s }
    }
    return { x: -1e6, y: -1e6 }
  }, [])

  /** Logical point to a CSS percentage position over the canvas (for tooltips). */
  const toPercent = useCallback((x: number, y: number) => {
    const L = layoutRef.current
    if (!L.placed) return { left: (100 * x) / L.w, top: (100 * y) / L.h }
    const p =
      L.placed.find((q) => x >= q.src.x && x <= q.src.x + q.src.w && y >= q.src.y && y <= q.src.y + q.src.h) ?? L.placed[0]
    return { left: (100 * (p.dx + (x - p.src.x) * p.s)) / L.w, top: (100 * (p.dy + (y - p.src.y) * p.s)) / L.h }
  }, [])

  return { canvasRef, timeRef, setTime, repaint: paint, toLogical, toPercent }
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
  /** Secondary label: dropped on narrow screens instead of overlapping. */
  minor?: boolean
  /** Shorter text used on narrow screens. */
  short?: string
  /** Keep the exact size (no phone minimum), e.g. text inside a fixed box. */
  fixed?: boolean
}

/**
 * Draw a label. On narrow screens the size is raised to MIN_TEXT_CSS_PX on
 * screen, `minor` labels are skipped and `short` replaces the text.
 */
export function text(ctx: CanvasRenderingContext2D, s: string, x: number, y: number, o: TextOpts) {
  const narrow = isNarrow()
  if (narrow && o.minor) return
  if (narrow && o.short !== undefined) s = o.short
  const size = o.fixed ? o.size : fitSize(o.size)
  ctx.font = `${o.weight ?? 400} ${size}px ${o.family ?? FONT.sans}`
  ctx.fillStyle = o.fill
  ctx.textAlign = o.anchor === 'middle' ? 'center' : o.anchor === 'end' ? 'right' : 'left'
  ctx.textBaseline = 'alphabetic'
  const ls = o.ls ? `${(o.ls * size).toFixed(2)}px` : '0px'
  if ('letterSpacing' in ctx) (ctx as CanvasRenderingContext2D & { letterSpacing: string }).letterSpacing = ls
  const prev = ctx.globalAlpha
  if (o.alpha !== undefined) ctx.globalAlpha = o.alpha
  ctx.fillText(s, x, y)
  ctx.globalAlpha = prev
}

export interface LegendItem {
  /** Width of the marker drawn before the label. */
  w: number
  /** Draw the marker with its left edge at x, centred vertically on yMid. */
  mark: (x: number, yMid: number) => void
  label: string
}

/**
 * Legend laid out left to right with measured widths, wrapping at maxX. Used
 * for phone layouts, where labels are larger than the fixed desktop spacing.
 * Returns the baseline of the last row.
 */
export function flowLegend(
  ctx: CanvasRenderingContext2D,
  items: LegendItem[],
  x0: number,
  y: number,
  maxX: number,
  o: TextOpts,
) {
  const size = fitSize(o.size)
  ctx.font = `${o.weight ?? 400} ${size}px ${o.family ?? FONT.sans}`
  if ('letterSpacing' in ctx) (ctx as CanvasRenderingContext2D & { letterSpacing: string }).letterSpacing = '0px'
  const gap = size * 0.4
  const sep = size * 1.1
  let x = x0
  for (const it of items) {
    const tw = ctx.measureText(it.label).width
    const need = it.w + gap + tw
    if (x > x0 && x + need > maxX) {
      x = x0
      y += size * 1.45
    }
    it.mark(x, y - size * 0.33)
    text(ctx, it.label, x + it.w + gap, y, { ...o, size, fixed: true })
    x += need + sep
  }
  return y
}

/** CSS width of an element, tracked with ResizeObserver (0 before layout). */
export function useElementWidth(ref: { current: Element | null }) {
  const [w, setW] = useState(0)
  useEffect(() => {
    const el = ref.current
    if (!el) return
    const upd = () => setW(el.clientWidth)
    upd()
    if (typeof ResizeObserver === 'undefined') return
    const ro = new ResizeObserver(upd)
    ro.observe(el)
    return () => ro.disconnect()
  }, [ref])
  return w
}

/** True when a figure `logicalWidth` wide would be squeezed below the narrow scale at `cssWidth`. */
export function narrowAt(cssWidth: number, logicalWidth: number) {
  return cssWidth > 0 && cssWidth / logicalWidth < NARROW_SCALE
}
