import { useCallback, useEffect, useLayoutEffect, useRef, useState, type RefObject } from 'react'

// Shared interaction layer for the hand-rolled 3-D canvas figures:
//   - drag (mouse, pen, one finger sideways) to rotate; vertical mouse drag tilts
//   - pinch, or wheel once the canvas has focus (click it, or Tab to it), to zoom
//   - arrow keys rotate / tilt, + and - zoom, 0 or Home resets
//   - pointer position in the figure's logical coordinates, for hover read-outs
//   - a tap (press and release without dragging) reports its logical position
// The wheel only zooms a focused canvas so that scrolling the page never gets
// trapped by a figure. Touch uses `touch-action: pan-y` (see .fig-orbit in
// index.css), so a vertical swipe still scrolls the page on phones.

export interface View {
  yaw: number
  pitch: number
  zoom: number
}

export interface OrbitOptions {
  /** Logical drawing width of the canvas (its draw-space units). */
  width: number
  /** Called whenever the view or the hover point changes (repaint). */
  onChange: () => void
  onTap?: (x: number, y: number) => void
  yawRange?: [number, number]
  pitchRange?: [number, number]
  zoomRange?: [number, number]
  /** Client to logical mapping (stacked phone layouts); default: scale by width. */
  toLogical?: (clientX: number, clientY: number) => { x: number; y: number }
}

const clamp = (v: number, r: [number, number]) => Math.max(r[0], Math.min(r[1], v))

export function useOrbit(canvasRef: RefObject<HTMLCanvasElement | null>, o: OrbitOptions) {
  const view = useRef<View>({ yaw: 0, pitch: 0, zoom: 1 })
  const hover = useRef<{ x: number; y: number } | null>(null)
  const [moved, setMoved] = useState(false)
  const opts = useRef(o)
  useLayoutEffect(() => {
    opts.current = o
  })

  useEffect(() => {
    const c = canvasRef.current
    if (!c) return
    const ptrs = new Map<number, { x: number; y: number }>()
    let travel = 0
    let pinchD = 0
    let pinchZ = 1
    const logical = (e: { clientX: number; clientY: number }) => {
      const map = opts.current.toLogical
      if (map) return map(e.clientX, e.clientY)
      const r = c.getBoundingClientRect()
      const s = opts.current.width / (r.width || 1)
      return { x: (e.clientX - r.left) * s, y: (e.clientY - r.top) * s }
    }
    const apply = (dyaw: number, dpitch: number, zmul: number) => {
      const v = view.current
      const op = opts.current
      v.yaw = clamp(v.yaw + dyaw, op.yawRange ?? [-Infinity, Infinity])
      v.pitch = clamp(v.pitch + dpitch, op.pitchRange ?? [-0.5, 0.8])
      v.zoom = clamp(v.zoom * zmul, op.zoomRange ?? [0.7, 2.2])
      setMoved(true)
      op.onChange()
    }
    const down = (e: PointerEvent) => {
      ptrs.set(e.pointerId, { x: e.clientX, y: e.clientY })
      travel = 0
      if (e.pointerType === 'mouse') c.setPointerCapture(e.pointerId)
      if (ptrs.size === 2) {
        const [a, b] = [...ptrs.values()]
        pinchD = Math.hypot(a.x - b.x, a.y - b.y)
        pinchZ = view.current.zoom
      }
    }
    const move = (e: PointerEvent) => {
      const p = ptrs.get(e.pointerId)
      if (e.pointerType === 'mouse') hover.current = logical(e)
      if (p) {
        const dx = e.clientX - p.x
        const dy = e.clientY - p.y
        p.x = e.clientX
        p.y = e.clientY
        travel += Math.abs(dx) + Math.abs(dy)
        if (ptrs.size === 1 && travel > 4) {
          apply(dx * 0.008, e.pointerType === 'touch' ? 0 : dy * 0.005, 1)
          return
        }
        if (ptrs.size === 2 && pinchD > 0) {
          const [a, b] = [...ptrs.values()]
          const d = Math.hypot(a.x - b.x, a.y - b.y)
          view.current.zoom = clamp((pinchZ * d) / pinchD, opts.current.zoomRange ?? [0.7, 2.2])
          setMoved(true)
          travel = 99
        }
      }
      opts.current.onChange()
    }
    const up = (e: PointerEvent) => {
      const had = ptrs.delete(e.pointerId)
      if (had && travel <= 4 && ptrs.size === 0) {
        const q = logical(e)
        hover.current = q
        opts.current.onTap?.(q.x, q.y)
        opts.current.onChange()
      }
    }
    const cancel = (e: PointerEvent) => {
      ptrs.delete(e.pointerId)
    }
    const leave = (e: PointerEvent) => {
      if (e.pointerType !== 'mouse') return
      hover.current = null
      opts.current.onChange()
    }
    const wheel = (e: WheelEvent) => {
      if (document.activeElement !== c && !e.ctrlKey) return
      e.preventDefault()
      apply(0, 0, Math.exp(-e.deltaY * 0.0015))
    }
    const key = (e: KeyboardEvent) => {
      if (e.altKey || e.metaKey || e.ctrlKey) return
      switch (e.key) {
        case 'ArrowLeft':
          apply(-0.1, 0, 1)
          break
        case 'ArrowRight':
          apply(0.1, 0, 1)
          break
        case 'ArrowUp':
          apply(0, -0.06, 1)
          break
        case 'ArrowDown':
          apply(0, 0.06, 1)
          break
        case '+':
        case '=':
          apply(0, 0, 1.12)
          break
        case '-':
        case '_':
          apply(0, 0, 1 / 1.12)
          break
        case '0':
        case 'Home':
          view.current = { yaw: 0, pitch: 0, zoom: 1 }
          setMoved(false)
          opts.current.onChange()
          break
        default:
          return
      }
      e.preventDefault()
    }
    c.addEventListener('pointerdown', down)
    c.addEventListener('pointermove', move)
    c.addEventListener('pointerup', up)
    c.addEventListener('pointercancel', cancel)
    c.addEventListener('pointerleave', leave)
    c.addEventListener('wheel', wheel, { passive: false })
    c.addEventListener('keydown', key)
    return () => {
      c.removeEventListener('pointerdown', down)
      c.removeEventListener('pointermove', move)
      c.removeEventListener('pointerup', up)
      c.removeEventListener('pointercancel', cancel)
      c.removeEventListener('pointerleave', leave)
      c.removeEventListener('wheel', wheel)
      c.removeEventListener('keydown', key)
    }
  }, [canvasRef])

  const reset = useCallback(() => {
    view.current = { yaw: 0, pitch: 0, zoom: 1 }
    setMoved(false)
    opts.current.onChange()
  }, [])

  return { view, hover, moved, reset }
}

/** Point-in-polygon (even-odd) for a flat [x0, y0, x1, y1, ...] list. */
export function pointInPoly(x: number, y: number, p: ArrayLike<number>): boolean {
  let inside = false
  const n = p.length
  for (let i = 0, j = n - 2; i < n; j = i, i += 2) {
    const xi = p[i]
    const yi = p[i + 1]
    const xj = p[j]
    const yj = p[j + 1]
    if (yi > y !== yj > y && x < ((xj - xi) * (y - yi)) / (yj - yi) + xi) inside = !inside
  }
  return inside
}

/** Hover read-out for a canvas: an HTML tooltip anchored at logical (x, y). */
export interface Tip {
  key: string
  x: number
  y: number
  title: string
  lines: string[]
}

/**
 * A tooltip that a draw function can "offer" every frame; React state only
 * changes when the hovered thing (its key) changes, so animating figures do not
 * re-render on every frame.
 */
export function useTip() {
  const [tip, setTip] = useState<Tip | null>(null)
  const last = useRef<string>('')
  const offer = useCallback((t: Tip | null) => {
    const k = t ? t.key : ''
    if (k === last.current) return
    last.current = k
    setTip(t)
  }, [])
  return { tip, offer }
}
