// One engine per page: a single Web Worker shared by every figure that runs the simulator.
// Runs for the visitor go ahead of the runs that fill a range chart.
import { useEffect, useRef, useState } from 'react'
import { DEFAULTS, PARAM, PARAMS, type ParamKey, type Settings } from './params'
import type { Outcome } from './explain'
import { fetchManifest } from './slice'
import type { DemoManifest, FromWorker, SimParams, SimResult, ToWorker } from './types'

interface Job {
  id: number
  params: SimParams
  full: boolean
  done: (r: SimResult) => void
  fail: (e: Error) => void
}

let worker: Worker | null = null
let current: Job | null = null
let queue: Job[] = []
let ids = 0

function pump() {
  if (current || !queue.length) return
  const i = queue.findIndex((j) => j.full)
  current = queue.splice(Math.max(0, i), 1)[0]
  if (!worker) {
    worker = new Worker(new URL('./worker.ts', import.meta.url), { type: 'module' })
    worker.onmessage = (ev: MessageEvent<FromWorker>) => {
      const job = current
      current = null
      if (ev.data.type === 'error') job?.fail(new Error(ev.data.message))
      else job?.done(ev.data.result)
      pump()
    }
    worker.onerror = () => {
      const all = [...(current ? [current] : []), ...queue]
      worker?.terminate()
      worker = current = null
      queue = []
      for (const j of all) j.fail(new Error('the simulation worker could not start'))
    }
  }
  const msg: ToWorker = { base: import.meta.env.BASE_URL, params: current.params, full: current.full }
  worker.postMessage(msg)
}

/** Starts a run; the returned function drops it if it has not started yet. */
function request(params: SimParams, full: boolean, done: Job['done'], fail: Job['fail']) {
  const id = ++ids
  let live = true
  queue.push({ id, params, full, done: (r) => live && done(r), fail: (e) => live && fail(e) })
  pump()
  return () => {
    live = false
    queue = queue.filter((j) => j.id !== id)
  }
}

export function useManifest(): DemoManifest | null | 'error' {
  const [m, setM] = useState<DemoManifest | null | 'error'>(null)
  useEffect(() => {
    let live = true
    fetchManifest(import.meta.env.BASE_URL)
      .then((x) => live && setM(x))
      .catch(() => live && setM('error'))
    return () => {
      live = false
    }
  }, [])
  return m
}

/** The engine starts by itself, except on a connection that asks to save data. */
export const autoStart = () => !(navigator as { connection?: { saveData?: boolean } }).connection?.saveData

export interface Runs {
  now: SimResult
  /** The run shown before the visitor's last change (a whole slider movement counts as one). */
  prev: SimResult | null
  /** The first run shown. */
  first: SimResult
}

/** Reruns the engine whenever the settings change. */
export function useRun(s: Settings, warmup_min: number, on = true): { runs: Runs | null; error: string | null } {
  const [runs, setRuns] = useState<Runs | null>(null)
  const [error, setError] = useState<string | null>(null)
  const shown = useRef<SimResult | null>(null)
  const before = useRef<SimResult | null>(null)
  const touched = useRef(0)
  const key = JSON.stringify(s)
  useEffect(() => {
    if (!on) return
    const t = performance.now()
    if (t - touched.current > 1200) before.current = shown.current
    touched.current = t
    let drop = () => {}
    const id = window.setTimeout(() => {
      drop = request(
        { ...(JSON.parse(key) as Settings), warmup_min },
        true,
        (r) => {
          shown.current = r
          setError(null)
          setRuns((o) => ({ now: r, prev: before.current, first: o?.first ?? r }))
        },
        (e) => setError(e.message),
      )
    }, 50)
    return () => {
      window.clearTimeout(id)
      drop()
    }
  }, [key, warmup_min, on])
  return { runs, error }
}

export interface RangePoint {
  value: number
  outcome: Outcome | null
}
const cache = new Map<string, Outcome>()

/** Runs every value of one setting, the others held at `s`. Points fill in as they finish. */
export function useRange(param: ParamKey, s: Settings, warmup_min: number, on: boolean): RangePoint[] {
  const [, redraw] = useState(0)
  const keyOf = (v: number) => PARAMS.map((p) => (p.key === param ? v : s[p.key])).join()
  const fixed = keyOf(NaN)
  useEffect(() => {
    if (!on) return
    const at = fixed.split(',').map(Number)
    const base = Object.fromEntries(PARAMS.map((p, i) => [p.key, at[i]])) as unknown as Settings
    const drops: (() => void)[] = []
    // Wait until the visitor has stopped moving a slider.
    const id = window.setTimeout(() => {
      for (const v of PARAM[param].grid) {
        const k = fixed.replace('NaN', String(v))
        if (cache.has(k)) continue
        drops.push(
          request(
            { ...DEFAULTS, ...base, [param]: v, warmup_min },
            false,
            (r) => {
              cache.set(k, r)
              redraw((n) => n + 1)
            },
            () => {},
          ),
        )
      }
    }, 250)
    return () => {
      window.clearTimeout(id)
      drops.forEach((d) => d())
    }
  }, [param, fixed, warmup_min, on])
  return PARAM[param].grid.map((value) => ({ value, outcome: cache.get(keyOf(value)) ?? null }))
}
