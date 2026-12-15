import { useSyncExternalStore } from 'react'

/**
 * Light / dark theme for the page and the figures.
 *
 * - The theme lives in `<html data-theme="light|dark">`. An inline script in
 *   index.html sets it before first paint (stored choice, else the system
 *   preference), so there is no flash of the wrong theme.
 * - index.css defines every colour as a CSS variable per theme. Figures read
 *   them through `C` (refreshed on every theme change), never as hex literals.
 * - `useCanvasFigure` repaints on theme change; SVG/JSX figures call
 *   `useTheme()` so React re-renders them.
 */

export type Theme = 'light' | 'dark'
const KEY = 'mmsim-theme'

/** CSS variable for each palette key. */
const VARS = {
  paper: '--paper',
  band: '--band',
  ink: '--ink',
  ink2: '--ink-2',
  ink3: '--ink-3',
  muted: '--muted',
  rule: '--rule',
  rule2: '--rule-2',
  /** axis lines, zero lines, control borders */
  axis: '--axis',
  /** faint grid lines */
  grid: '--grid',
  /** 3-D side faces of empty boxes */
  face: '--face',
  /** soft connector lines */
  soft: '--soft',
  /** mid-grey marks (negatives, inactive) */
  neutral: '--neutral',
  neutralD: '--neutral-d',
  neutralL: '--neutral-l',
  bid: '--bid',
  bidDeep: '--bid-deep',
  ask: '--ask',
  amber: '--amber',
} as const

export type PaletteKey = keyof typeof VARS

/** Light-theme fallbacks (identical to index.css), used before the DOM exists. */
const LIGHT: Record<PaletteKey, string> = {
  paper: '#FDFDFB',
  band: '#F4F3EE',
  ink: '#16181D',
  ink2: '#3D4048',
  ink3: '#4A4D55',
  muted: '#6B6E76',
  rule: '#E3E2DC',
  rule2: '#DCDAD2',
  axis: '#C9C7BF',
  grid: '#ECEBE6',
  face: '#E6E5DF',
  soft: '#D6D4CC',
  neutral: '#9A9CA3',
  neutralD: '#8E9098',
  neutralL: '#B9BBC0',
  bid: '#1F4E99',
  bidDeep: '#163A73',
  ask: '#B4442C',
  amber: '#9A5B12',
}

/** Current palette. Mutated in place on theme change, so read it at draw time. */
export const C: Record<PaletteKey, string> = { ...LIGHT }

let theme: Theme = 'light'
const listeners = new Set<() => void>()
const toneCache = new Map<string, string>()

function readPalette() {
  const cs = getComputedStyle(document.documentElement)
  for (const k of Object.keys(VARS) as PaletteKey[]) {
    const v = cs.getPropertyValue(VARS[k]).trim()
    C[k] = v || LIGHT[k]
  }
  toneCache.clear()
}

function stored(): Theme | null {
  try {
    const v = localStorage.getItem(KEY)
    return v === 'light' || v === 'dark' ? v : null
  } catch {
    return null
  }
}

function systemTheme(): Theme {
  return typeof matchMedia !== 'undefined' && matchMedia('(prefers-color-scheme: dark)').matches ? 'dark' : 'light'
}

function apply(t: Theme) {
  theme = t
  const root = document.documentElement
  root.dataset.theme = t
  root.style.colorScheme = t
  readPalette()
  document.querySelector('meta[name="theme-color"]')?.setAttribute('content', C.paper)
  listeners.forEach((f) => f())
}

if (typeof document !== 'undefined') {
  const t = document.documentElement.dataset.theme
  apply(t === 'dark' || t === 'light' ? t : (stored() ?? systemTheme()))
  if (typeof matchMedia !== 'undefined') {
    matchMedia('(prefers-color-scheme: dark)').addEventListener('change', () => {
      if (!stored()) apply(systemTheme())
    })
  }
  // re-read once every stylesheet has certainly applied
  if (document.readyState !== 'complete') addEventListener('load', () => apply(theme), { once: true })
}

export function getTheme(): Theme {
  return theme
}

/** User choice from the Nav toggle; persisted in localStorage. */
export function setTheme(t: Theme) {
  try {
    localStorage.setItem(KEY, t)
  } catch {
    /* private mode: the choice lasts for this page only */
  }
  apply(t)
}

export function subscribeTheme(f: () => void) {
  listeners.add(f)
  return () => {
    listeners.delete(f)
  }
}

/** Re-render the calling component when the theme changes. */
export function useTheme(): Theme {
  return useSyncExternalStore(subscribeTheme, getTheme, () => 'light')
}

/**
 * A tinted colour from the light-theme design, `hsl(h, s%, l%)`, as used in
 * ramps where high lightness = weak / close to paper and low lightness =
 * strong. In dark mode the lightness is mirrored around the paper so weak
 * values sink into the dark paper and strong values become bright.
 */
export function tone(h: number, s: number, l: number): string {
  l = Math.round(l * 10) / 10
  if (toneCache.size > 4096) toneCache.clear()
  const key = h + ',' + s + ',' + l
  let c = toneCache.get(key)
  if (!c) {
    if (theme === 'dark') {
      const L = Math.max(14, Math.min(86, 110 - l))
      c = `hsl(${h},${Math.round(s * 0.8)}%,${L.toFixed(1)}%)`
    } else c = `hsl(${h},${s}%,${l}%)`
    toneCache.set(key, c)
  }
  return c
}

/**
 * A lit 3-D face colour from the light-theme design. Unlike `tone`, this keeps
 * the order of lightness (lit tops stay lighter than shaded sides) in dark
 * mode and compresses the range into one that sits on the dark paper.
 */
export function shade(h: number, s: number, l: number): string {
  l = Math.round(l * 10) / 10
  if (toneCache.size > 4096) toneCache.clear()
  const key = 's' + h + ',' + s + ',' + l
  let c = toneCache.get(key)
  if (!c) {
    if (theme === 'dark') {
      const L = 12 + l * 0.52
      c = `hsl(${h},${Math.round(s * 0.75)}%,${L.toFixed(1)}%)`
    } else c = `hsl(${h},${s}%,${l}%)`
    toneCache.set(key, c)
  }
  return c
}
