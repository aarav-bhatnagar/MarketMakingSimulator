// Guards what public/data/ ships (SPEC §10): charts and statistics of logged runs only. Every
// field is listed here and unknown ones are refused, so prices, quotes, fills or events cannot
// slip in; every entry needs a run ID; a time series needs points at least 10 minutes apart.
// Used by the Vite build on public/ and again on the output. Types: src/data/types.ts.
import { existsSync, readdirSync, readFileSync } from 'node:fs'
import { join } from 'node:path'

export const RESULTS_SCHEMA_VERSION = 2
export const MIN_STEP_MIN = 10
const DEV_DATES = ['2024-12-01', '2025-01-01', '2025-02-01', '2025-03-01']

const is = (test, what) => (v, at) => {
  if (!test(v)) throw new Error(`${at}: expected ${what}, got ${JSON.stringify(v)?.slice(0, 60)}`)
}
const num = is(Number.isFinite, 'a finite number')
const text = is((v) => typeof v === 'string' && v !== '', 'text')
const bool = is((v) => typeof v === 'boolean', 'true or false')
const stage = is((v) => v === 'development' || v === 'test', 'a stage')
const runId = is((v) => typeof v === 'string' && /^\d{8}T\d{6}Z_\S+$/.test(v), 'a run ID')
const date = is((v) => typeof v === 'string' && /^\d{4}-\d{2}-\d{2}$/.test(v), 'a date')
const version = is((v) => v === RESULTS_SCHEMA_VERSION, `schema version ${RESULTS_SCHEMA_VERSION}`)
const list = (item) => (v, at) => {
  if (!Array.isArray(v)) throw new Error(`${at}: expected a list`)
  v.forEach((x, i) => item(x, `${at}[${i}]`))
}
const map = (item) => (v, at) => {
  if (v === null || typeof v !== 'object' || Array.isArray(v)) throw new Error(`${at}: expected an object`)
  for (const k of Object.keys(v)) item(v[k], `${at}.${k}`)
}
const obj = (fields) => (v, at) => {
  map(() => {})(v, at)
  for (const k of Object.keys(v)) if (!Object.hasOwn(fields, k)) throw new Error(`${at}: unknown field "${k}"`)
  for (const k of Object.keys(fields)) fields[k](v[k], `${at}.${k}`)
}
const times = (v, at) => {
  list(num)(v, at)
  for (let i = 1; i < v.length; i++)
    if (!(v[i] - v[i - 1] >= MIN_STEP_MIN)) throw new Error(`${at}: points ${v[i - 1]} and ${v[i]} are less than ${MIN_STEP_MIN} minutes apart`)
}

const interval = (v, at) => {
  obj({ value: num, lo: num, hi: num, level: num })(v, at)
  if (!(v.lo <= v.hi && v.level > 0 && v.level < 1)) throw new Error(`${at}: not an interval`)
}
const arms = (item) => obj({ as: item, as_ml: item })
const result = obj({ net: num, fills: num })

const RESULTS = obj({
  schema_version: version,
  generated_by: text,
  studies: list(
    obj({
      id: text, run_id: runId, stage, git_commit: text, git_dirty: bool, runs: num, symbols: list(text), dates: list(date),
      maker_bps: num, taker_bps: num, latency_ms: num, fill_floor: num, series: map(text),
      cells: list(
        obj({
          symbol: text, cell: text, width_bps: num, gamma_per_bp: num, requote_bps: num, max_age_s: num, min_fills: num,
          days: list(obj({ date, net: num, fills: num })),
          mean: obj({ net: num, spread_capture: num, inventory: num, maker_fees: num, eod_exit: num, fills: num }),
        }),
      ),
    }),
  ),
  comparisons: list(
    obj({
      run_id: runId, stage, scope: text, sharpe: arms(interval), delta_sharpe: interval,
      controls: list(obj({ label: text, net: num, fills: num })),
      days: list(obj({ date, symbol: text, as: result, as_ml: result })),
    }),
  ),
  ablations: list(obj({ run_id: runId, stage, group: text, label: text, scope: text, delta_sharpe: interval })),
  bench: list(obj({ run_id: runId, label: text, value: num, unit: text })),
})

const SERIES = obj({
  schema_version: version, run_id: runId, stage, symbol: text,
  days: list(obj({ date, t_min: times })),
  cum_pnl: map(list(list(num))),
})

/** Throws unless every file in `root`/data follows the schema and the publication rules. */
export function checkResults(root) {
  const dir = join(root, 'data')
  const fail = (why) => {
    throw new Error(`results check failed in ${dir}: ${why}`)
  }
  if (!existsSync(join(dir, 'results.json'))) fail('results.json is missing')
  const read = (f) => JSON.parse(readFileSync(join(dir, f), 'utf8'))
  try {
    const res = read('results.json')
    RESULTS(res, 'results.json')
    for (const x of [...res.studies, ...res.comparisons])
      for (const d of x.dates ?? x.days.map((q) => q.date))
        if (DEV_DATES.includes(d) !== (x.stage === 'development')) throw new Error(`${x.run_id}: ${d} is not a ${x.stage} day`)
    const allowed = new Set(['dataset.json', 'results.json'])
    for (const s of res.studies)
      for (const [symbol, file] of Object.entries(s.series)) {
        allowed.add(file)
        const x = read(file)
        SERIES(x, file)
        if (x.run_id !== s.run_id || x.stage !== s.stage || x.symbol !== symbol) throw new Error(`${file}: belongs to another study`)
        for (const c of s.cells.filter((q) => q.symbol === symbol)) {
          const v = x.cum_pnl[c.cell]
          if (v?.length !== x.days.length || v.some((d, i) => d.length !== x.days[i].t_min.length))
            throw new Error(`${file}: ${c.cell} does not match the sample times`)
        }
      }
    for (const e of readdirSync(dir, { recursive: true, withFileTypes: true })) {
      const p = join(e.parentPath, e.name).slice(dir.length + 1).replaceAll('\\', '/')
      if (e.isFile() && !allowed.has(p)) throw new Error(`unexpected file ${p}`)
    }
  } catch (e) {
    fail(e.message)
  }
}
