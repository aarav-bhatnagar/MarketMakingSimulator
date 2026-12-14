// Numbers the page may state before results.json exists. Each one is real and
// cites where it was logged. Headline research numbers (Sharpe, CIs, orders/s,
// add-order latency) are NOT here: they stay as visible placeholders until a
// logged run fills them via results.json (M8-M10).

export const KNOWN = {
  /** docs/PROJECT.md §6.1 (M2): `validate` on all 24 days. */
  l2Validation: {
    mismatches: 0,
    batchEnds: '112.4M',
    days: 24,
    source: 'docs/PROJECT.md §6.1, M2 validate run',
  },
  /** docs/PROJECT.md §10 (M2): bench, `apply` with I/O excluded, median over 24 files. */
  l2Throughput: {
    text: '≈94M',
    unit: 'events/s',
    preliminary: true,
    note: 'preliminary, re-measured at M9',
    source: 'docs/PROJECT.md §10, M2 bench (median over 24 files, I/O excluded)',
  },
  /** docs/PROJECT.md §10 (M2): same two days, fast book vs std::map reference. */
  vsReference: {
    text: '≈16×',
    source: 'docs/PROJECT.md §10, M2 bench (128.0M vs 8.0M events/s on the same two days)',
  },
} as const
