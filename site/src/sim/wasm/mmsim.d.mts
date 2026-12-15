/** Type of the generated Emscripten glue (scripts/build_wasm.sh). */
export interface MmsimModule {
  HEAPU8: Uint8Array
  HEAPF64: Float64Array
  UTF8ToString(ptr: number): string
  _mm_alloc(n: number): number
  _mm_free(p: number): void
  _mm_error(): number
  _mm_names(which: number): number
  _mm_load_slice(p: number, n: number): number
  _mm_load_signal(p: number, n: number): number
  _mm_run(params: number): number
  _mm_data(which: number): number
  _mm_size(which: number): number
}
export default function createMmsim(opts?: { wasmBinary?: ArrayBuffer | Uint8Array }): Promise<MmsimModule>
