#!/usr/bin/env node
// Builds site/public/data/dataset.json from the converter's per-day statistics
// files (data/bin/<SYM>_<YYYYMMDD>.stats.json, written by mmml.data.convert).
//
// Usage (from the repo root):
//   node site/scripts/build-dataset.mjs [--in data/bin] [--out site/public/data/dataset.json]
//   npm --prefix site run data:dataset
//
// The stats files live under data/, which is gitignored; the generated JSON is
// small and IS committed, so the site builds without the raw data. Re-run this
// script whenever the converter is re-run. The output schema is `Dataset` in
// site/src/data/types.ts (bump DATASET_SCHEMA_VERSION in both places together).
//
// Only aggregate counts are copied. Absolute file paths and file hashes are not.

import { readdirSync, readFileSync, writeFileSync, mkdirSync } from 'node:fs'
import { dirname, join, resolve } from 'node:path'
import { fileURLToPath } from 'node:url'

const DATASET_SCHEMA_VERSION = 1

const here = dirname(fileURLToPath(import.meta.url))
const repo = resolve(here, '..', '..')
const args = process.argv.slice(2)
const arg = (name, dflt) => {
  const i = args.indexOf(name)
  return i >= 0 && args[i + 1] ? resolve(args[i + 1]) : dflt
}
const inDir = arg('--in', join(repo, 'data', 'bin'))
const outFile = arg('--out', join(repo, 'site', 'public', 'data', 'dataset.json'))

const files = readdirSync(inDir).filter((f) => /^[A-Z0-9]+_\d{8}\.stats\.json$/.test(f)).sort()
if (files.length === 0) {
  console.error(`No *.stats.json files found in ${inDir}`)
  process.exit(1)
}

const need = (v, what, f) => {
  if (v === undefined || v === null || Number.isNaN(v)) throw new Error(`${f}: missing ${what}`)
  return v
}

const days = files.map((f) => {
  const s = JSON.parse(readFileSync(join(inDir, f), 'utf8'))
  const lat = s.feed_latency_sampled_us ?? {}
  const nEvents = need(s.n_events, 'n_events', f)
  const nBook = need(s.n_book, 'n_book', f)
  const nTrades = need(s.n_trades, 'n_trades', f)
  if (nBook + nTrades !== nEvents) throw new Error(`${f}: n_book + n_trades != n_events`)
  return {
    symbol: need(s.symbol, 'symbol', f),
    date: need(s.date, 'date', f),
    n_events: nEvents,
    n_book: nBook,
    n_trades: nTrades,
    feed_latency_p50_us: need(lat.p50, 'feed_latency_sampled_us.p50', f),
    feed_latency_p99_us: need(lat.p99, 'feed_latency_sampled_us.p99', f),
    snapshot_blocks: need(s.book?.snapshot_blocks, 'book.snapshot_blocks', f),
    n_level_deletes: need(s.book?.zero_qty_rows, 'book.zero_qty_rows', f),
    tick_size: need(s.tick_size, 'tick_size', f),
    lot_size: need(s.lot_size, 'lot_size', f),
  }
})

days.sort((a, b) => (a.symbol === b.symbol ? a.date.localeCompare(b.date) : a.symbol.localeCompare(b.symbol)))

const sum = (k) => days.reduce((acc, d) => acc + d[k], 0)
const out = {
  schema_version: DATASET_SCHEMA_VERSION,
  source: 'data/bin/*.stats.json (mmml.data.convert)',
  generated_by: 'site/scripts/build-dataset.mjs',
  totals: {
    symbol_days: days.length,
    n_events: sum('n_events'),
    n_book: sum('n_book'),
    n_trades: sum('n_trades'),
    n_level_deletes: sum('n_level_deletes'),
  },
  days,
}

mkdirSync(dirname(outFile), { recursive: true })
writeFileSync(outFile, JSON.stringify(out, null, 1) + '\n')
console.log(
  `Wrote ${outFile}: ${days.length} symbol-days, ${out.totals.n_events.toLocaleString('en-US')} events, ` +
    `${out.totals.n_trades.toLocaleString('en-US')} trades`,
)
