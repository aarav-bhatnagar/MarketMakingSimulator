// Numbers the pages state directly. Each one cites where it was logged. Trading results are
// not here: they can only come from results.json, with a run ID.

export const KNOWN = {
  /** docs/PROJECT.md §8: `validate` on all 24 days. */
  l2Validation: { mismatches: 0, batchEnds: '112.4M', days: 24 },
} as const

export const EVIDENCE = {
  /** results/summary/data_summary.md: 2,664,257,228 */
  events: '2.66 bn',
  batchEnds: '112.4 million',
  /** docs/PROJECT.md §8: ETH 2025-11-01 rebuilt from the raw CSV files */
  rowCheck: '71.6 million',
  /** docs/PROJECT.md §8 */
  cppTests: 166,
  pyTests: 259,
} as const
