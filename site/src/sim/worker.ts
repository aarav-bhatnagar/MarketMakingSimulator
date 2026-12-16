// Runs the simulator off the main thread. The module and the market load on the first run.
import { SimEngine } from './engine.ts'
import { fetchGz, fetchManifest } from './slice.ts'
import type { FromWorker, ToWorker } from './types.ts'

const post = (m: FromWorker, transfer: Transferable[] = []) => self.postMessage(m, { transfer })

let engine: Promise<SimEngine> | null = null

async function load(base: string): Promise<SimEngine> {
  await fetchManifest(base) // refuses anything but the synthetic market
  const [e, slice, signal] = await Promise.all([
    SimEngine.create(),
    fetchGz(`${base}demo/slice.bin.gz`),
    fetchGz(`${base}demo/signal.bin.gz`),
  ])
  e.loadSlice(slice)
  e.loadSignal(signal)
  return e
}

self.onmessage = async (ev: MessageEvent<ToWorker>) => {
  try {
    engine ??= load(ev.data.base)
    const r = (await engine).run(ev.data.params)
    // A range chart needs only the sums, not the fills and the trace.
    const result = ev.data.full ? r : { ...r, fills: new Float64Array(), trace: new Float64Array() }
    post({ type: 'result', result }, [result.fills.buffer, result.trace.buffer])
  } catch (err) {
    engine = null
    post({ type: 'error', message: err instanceof Error ? err.message : String(err) })
  }
}
