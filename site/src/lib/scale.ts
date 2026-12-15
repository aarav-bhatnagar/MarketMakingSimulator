/** Round tick values covering [lo, hi] and zero; the first and last are the axis ends. */
export function niceTicks(lo: number, hi: number, count = 4): number[] {
  lo = Math.min(0, lo)
  hi = Math.max(0, hi)
  if (hi === lo) hi = 1
  const raw = (hi - lo) / count
  const p = 10 ** Math.floor(Math.log10(raw))
  const step = p * [1, 2, 5, 10].find((m) => m * p >= raw * 0.999)!
  const a = Math.floor(lo / step + 1e-9)
  const b = Math.ceil(hi / step - 1e-9)
  return Array.from({ length: b - a + 1 }, (_, i) => Number(((a + i) * step).toPrecision(12)))
}

/** Linear up to `linear`, then logarithmic, in both directions. */
export const symlog = (v: number, linear: number) =>
  Math.abs(v) <= linear ? v / linear : Math.sign(v) * (1 + Math.log10(Math.abs(v) / linear))
