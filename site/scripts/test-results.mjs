#!/usr/bin/env node
// npm --prefix site run test:results. Checks (1) that the publication guard accepts the committed
// data and refuses broken copies, and (2) that the result components show "pending" without data
// and every number with it. The fixture below is invented for this test and is never published.
import assert from 'node:assert/strict'
import { cpSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs'
import { tmpdir } from 'node:os'
import { join, resolve } from 'node:path'
import { fileURLToPath } from 'node:url'
import { createElement } from 'react'
import { renderToStaticMarkup } from 'react-dom/server'
import { createServer } from 'vite'
import { checkResults } from './check-results.mjs'

const site = resolve(fileURLToPath(import.meta.url), '../..')
const real = JSON.parse(readFileSync(join(site, 'scripts/fixtures/data/results.json'), 'utf8'))

const run_id = '20990101T000000Z_fixture'
const iv = (value, half) => ({ value, lo: value - half, hi: value + half, level: 0.95 })
const days = (symbol) =>
  Array.from({ length: 8 }, (_, i) => ({
    date: `2025-${String(i + 4).padStart(2, '0')}-01`, symbol, as: { net: 10 * i, fills: 200 }, as_ml: { net: 10 * i + 7.5 * (i - 3), fills: 180 },
  }))
const comparison = (scope, d) => ({
  run_id, stage: 'test', scope, days: d, sharpe: { as: iv(-3.21, 4), as_ml: iv(-1.43, 4.5) }, delta_sharpe: iv(1.78, 2.5),
  controls: [{ label: 'flat', net: 0, fills: 0 }, { label: 'fill-matched AS', net: -12.3, fills: 181 }],
})
const ablation = (group, label, v) => ({ run_id, stage: 'test', group, label, scope: 'Pooled', delta_sharpe: iv(v, 2) })
export const fixture = {
  ...real,
  comparisons: [comparison('BTCUSDT', days('BTCUSDT')), comparison('ETHUSDT', days('ETHUSDT')), comparison('Pooled', [...days('BTCUSDT'), ...days('ETHUSDT')])],
  ablations: [ablation('Order latency', '1 ms', 2.11), ablation('Order latency', '20 ms', -0.37), ablation('Cancel model', 'front', 1.05)],
  bench: [{ run_id, label: 'Add order, 99th percentile', value: 123, unit: 'ns' }],
}
const at = process.argv.indexOf('--write-fixture')
if (at > 0) {
  writeFileSync(process.argv[at + 1], JSON.stringify(fixture))
  process.exit(0)
}

// --- the guard
checkResults(join(site, 'public'))
checkResults(join(site, 'scripts/fixtures'))
const tmp = mkdtempSync(join(tmpdir(), 'results-'))
const series = real.studies[0].series.BTCUSDT
const withCopy = (file, edit) => {
  cpSync(join(site, 'scripts/fixtures/data'), join(tmp, 'data'), { recursive: true })
  const p = join(tmp, 'data', file)
  const x = file === 'extra.json' ? {} : JSON.parse(readFileSync(p, 'utf8'))
  edit(x)
  writeFileSync(p, JSON.stringify(x))
  try {
    checkResults(tmp)
  } finally {
    rmSync(join(tmp, 'data'), { recursive: true })
  }
}
const refused = (why, file, edit) => assert.throws(() => withCopy(file, edit), why)
withCopy('results.json', (x) => Object.assign(x, fixture))
refused(/less than 10 minutes/, series, (x) => (x.days[0].t_min[1] = 9))
refused(/less than 10 minutes/, series, (x) => (x.days[0].t_min[2] = x.days[0].t_min[1]))
refused(/sample times/, series, (x) => Object.values(x.cum_pnl)[0][0].push(1))
refused(/unknown field "mid"/, series, (x) => (x.mid = [1]))
refused(/another study/, series, (x) => (x.stage = 'test'))
refused(/unknown field "fills_list"/, 'results.json', (x) => (x.studies[0].cells[0].fills_list = []))
refused(/run ID/, 'results.json', (x) => (x.studies[0].run_id = ''))
refused(/not a test day/, 'results.json', (x) => (x.studies[0].stage = 'test'))
refused(/not a development day/, 'results.json', (x) => (x.comparisons = [{ ...fixture.comparisons[0], stage: 'development' }]))
refused(/unexpected file extra.json/, 'extra.json', () => {})
rmSync(tmp, { recursive: true })
console.log('guard: committed data accepted, 10 broken copies refused')

// --- the components
const vite = await createServer({ root: site, appType: 'custom', logLevel: 'error', server: { middlewareMode: true, ws: false } })
try {
  const { FinalResults } = await vite.ssrLoadModule('/src/components/FinalResults.tsx')
  const { Finding } = await vite.ssrLoadModule('/src/components/DevResults.tsx')
  const html = (c, p) => renderToStaticMarkup(createElement(c, p)).replace(/<[^>]+>/g, '|')
  for (const results of [null, { ...real, comparisons: [], ablations: [], bench: [] }]) {
    const s = html(FinalResults, { results, stage: 'test' })
    assert.ok(s.includes('[X] → [Y]') && s.includes('[lo, hi]'))
    assert.equal(s.split('pending|').length - 1, 3)
    assert.ok(!s.includes('Run '))
  }
  const s = html(FinalResults, { results: fixture, stage: 'test' })
  for (const want of ['−3.21 [−7.21, 0.79]', '−1.43 [−5.93, 3.07]', '1.78 [−0.72, 4.28]', '−22.5', '+30.0', '1 Apr 2025', '−0.37 [−2.37, 1.63]', '−12.3', '123 ns', run_id])
    assert.ok(s.includes(want), `missing ${want}`)
  assert.ok(!s.includes('pending') && !s.includes('[X]'))
  assert.ok(!html(FinalResults, { results: fixture, stage: 'development' }).includes('1.78'), 'stages are kept apart')
  console.log('components: pending without data, every fixture number with data')

  // The heading of the development section, shown only when a study is published, states this finding.
  const study = real.studies.find((x) => x.id === 'as1')
  assert.deepEqual(study.cells.filter((c) => c.min_fills >= study.fill_floor && c.mean.net > 0), [])
  assert.match(html(Finding, { study }), /and none of them/)
  console.log('finding: no eligible development setting has a positive mean')
} finally {
  await vite.close()
}
