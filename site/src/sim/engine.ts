// Thin typed wrapper over the WebAssembly module. No DOM, so the worker and the Node test
// (site/scripts/test-sim.mjs) run the same code.
import createMmsim, { type MmsimModule } from './wasm/mmsim.mjs'
import { FILL, SUMMARY_KEYS, TRACE, type SimParams, type SimResult, type SimSummary } from './types.ts'

const PARAM_KEYS: (keyof SimParams)[] = [
  'gamma', 'latency_us', 'maker_bps', 'order_notional', 'q_max_units', 'cancel_model', 'alpha', 'warmup_min',
]
const BLOCK = { summary: 0, fills: 1, trace: 2, events: 3 } as const

export class SimEngine {
  private readonly m: MmsimModule

  private constructor(m: MmsimModule) {
    this.m = m
    const expected = [PARAM_KEYS, SUMMARY_KEYS, Object.keys(FILL), Object.keys(TRACE)]
    expected.forEach((keys, i) => {
      if (m.UTF8ToString(m._mm_names(i)) !== keys.join(',')) throw new Error(`WebAssembly interface ${i} does not match types.ts`)
    })
  }

  static async create(wasmBinary?: Uint8Array): Promise<SimEngine> {
    return new SimEngine(await createMmsim(wasmBinary ? { wasmBinary } : undefined))
  }

  private load(bytes: Uint8Array, fn: (p: number, n: number) => number) {
    const p = this.m._mm_alloc(bytes.length)
    if (!p) throw new Error('out of memory')
    this.m.HEAPU8.set(bytes, p)
    const rc = fn(p, bytes.length)
    this.m._mm_free(p)
    if (rc !== 0) throw new Error(this.m.UTF8ToString(this.m._mm_error()))
  }

  loadSlice(bytes: Uint8Array) {
    this.load(bytes, this.m._mm_load_slice)
  }

  loadSignal(bytes: Uint8Array) {
    this.load(bytes, this.m._mm_load_signal)
  }

  private doubles(block: number): Float64Array<ArrayBuffer> {
    const at = this.m._mm_data(block) / 8
    return new Float64Array(this.m.HEAPF64.subarray(at, at + this.m._mm_size(block)))
  }

  /** The decoded .evt records (copy), for the round-trip check. */
  events(): Uint8Array {
    const at = this.m._mm_data(BLOCK.events)
    return this.m.HEAPU8.slice(at, at + this.m._mm_size(BLOCK.events))
  }

  run(params: SimParams): SimResult {
    const p = this.m._mm_alloc(PARAM_KEYS.length * 8)
    this.m.HEAPF64.set(PARAM_KEYS.map((k) => params[k]), p / 8)
    const t0 = performance.now()
    const rc = this.m._mm_run(p)
    const wall_ms = performance.now() - t0
    this.m._mm_free(p)
    if (rc !== 0) throw new Error(this.m.UTF8ToString(this.m._mm_error()))
    const s = this.doubles(BLOCK.summary)
    const summary = Object.fromEntries(SUMMARY_KEYS.map((k, i) => [k, s[i]])) as SimSummary
    return { params, summary, fills: this.doubles(BLOCK.fills), trace: this.doubles(BLOCK.trace), wall_ms }
  }
}
