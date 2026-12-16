#!/usr/bin/env node
// Checks the WebAssembly simulator on the synthetic demo market (npm --prefix site run test:sim):
// round trip of the events, the signal against its formula, determinism across runs and fresh
// instances, accounting, and input validation. With --native DIR it also compares every run
// directory in DIR, written by the native mmsim on the same market, exactly: all numbers in
// summary.json that the browser reports, every row of fills.csv, and pnl_1min.csv against the
// trace. The Simulator page prints the commands that make them (nativeCommand in src/sim/params.ts);
// --commands prints those commands for settings that together change every parameter.
// It also checks every statement the site makes about a setting, over that setting's whole range.
import assert from 'node:assert/strict'
import { createHash } from 'node:crypto'
import { existsSync, readdirSync, readFileSync } from 'node:fs'
import { join, resolve } from 'node:path'
import { fileURLToPath } from 'node:url'
import { gunzipSync } from 'node:zlib'
import { SimEngine } from '../src/sim/engine.ts'
import { PARTS, breakEvenFee, compare, explain } from '../src/sim/explain.ts'
import { DEFAULTS, PARAM, PARAMS, PRESETS, fromQuery, nativeCommand, toQuery } from '../src/sim/params.ts'
import { checkDemo } from './check-demo.mjs'
import { CANCEL_MODELS, FILL, FILL_COLS, TRACE, TRACE_COLS } from '../src/sim/types.ts'

const site = resolve(fileURLToPath(import.meta.url), '../..')
const dir = join(site, 'public/demo')
checkDemo(join(site, 'public'))
const manifest = JSON.parse(readFileSync(join(dir, 'manifest.json'), 'utf8'))
const wasm = readFileSync(join(site, 'src/sim/wasm/mmsim.wasm'))
const gz = (f) => gunzipSync(readFileSync(join(dir, f)))
const make = async () => {
  const e = await SimEngine.create(wasm)
  e.loadSlice(gz('slice.bin.gz'))
  e.loadSignal(gz('signal.bin.gz'))
  return e
}
const base = { ...DEFAULTS, warmup_min: manifest.warmup_min }
const everything = {
  extra_half_spread_bps: 0.1, maker_bps: -0.5, gamma: 0.005, latency_us: 200000, order_notional: 500, q_max_units: 2,
  cancel_model: CANCEL_MODELS.back, alpha: 1.2,
}
if (process.argv.includes('--commands')) {
  for (const s of [DEFAULTS, everything]) console.log(nativeCommand(s, manifest.warmup_min).join('\r\n'))
  process.exit(0)
}
const hash = (r) =>
  createHash('sha256').update(JSON.stringify(r.summary)).update(new Uint8Array(r.fills.buffer)).update(new Uint8Array(r.trace.buffer)).digest('hex')

const e = await make()
const ev = e.events()
assert.equal(ev.length, manifest.n_events * 32)
assert.equal(createHash('sha256').update(ev).digest('hex'), manifest.events_sha256, 'slice round trip')
console.log(`slice: ${manifest.n_events} events, byte-identical to the .evt records`)

// The signal is the published formula on the book at T, recomputed here from the events alone.
{
  const v = new DataView(ev.buffer, ev.byteOffset, ev.byteLength)
  const sig = gz('signal.bin.gz')
  const { levels, coef_ticks, n_records } = manifest.signal
  assert.equal(sig.length, 32 + 16 * n_records)
  const book = [new Map(), new Map()]
  let i = 0
  for (let k = 0; k < n_records; k++) {
    const T = sig.readBigInt64LE(32 + 16 * k)
    for (; i < manifest.n_events && v.getBigInt64(32 * i, true) <= T; i++) {
      if (v.getUint8(32 * i + 28) !== 0) continue
      const side = book[v.getUint8(32 * i + 29)], px = v.getInt32(32 * i + 24, true), q = Number(v.getBigInt64(32 * i + 16, true))
      if (q) side.set(px, q)
      else side.delete(px)
    }
    const bid = [...book[0].keys()].sort((a, b) => b - a), ask = [...book[1].keys()].sort((a, b) => a - b)
    const b = bid.slice(0, levels).reduce((s, p) => s + book[0].get(p), 0), a = ask.slice(0, levels).reduce((s, p) => s + book[1].get(p), 0)
    const want = Math.fround((coef_ticks * ((b - a) / (b + a))) / (0.5 * (bid[0] + ask[0])))
    assert.equal(sig.readFloatLE(40 + 16 * k), want, `signal at record ${k}`)
  }
  console.log(`signal: ${n_records} records equal the imbalance formula on the book at that time`)
}

function checkAccounting(r, name) {
  const s = r.summary
  const unit = manifest.tick_size * manifest.lot_size
  assert.ok(s.ledger_ok && s.engine_ok && s.qmax_ok, `${name}: engine checks`)
  assert.equal(s.final_position_lots, 0, `${name}: flat at the end`)
  assert.ok(s.max_abs_q_lots <= s.q_max_lots)
  // Independent ledger from the fill rows, in exact integers.
  let pos = 0, cash = 0n, fees = 0, maker = 0
  for (let i = 0; i < r.fills.length; i += FILL_COLS) {
    const buy = r.fills[i + FILL.side] === 0
    const q = r.fills[i + FILL.qty_lots], px = r.fills[i + FILL.px_ticks]
    pos += buy ? q : -q
    cash += (buy ? -1n : 1n) * BigInt(q) * BigInt(px)
    fees += r.fills[i + FILL.fee]
    if (r.fills[i + FILL.source] !== 4) maker++
    assert.equal(pos, r.fills[i + FILL.position_after_lots], `${name}: position after fill`)
    assert.ok(Math.abs(pos) <= s.q_max_lots, `${name}: inventory limit`)
  }
  assert.equal(pos, 0)
  assert.equal(maker, s.fills)
  const pnl = Number(cash) * unit - fees
  assert.ok(Math.abs(pnl - s.pnl_net) < 1e-6, `${name}: PnL from fills ${pnl} vs ${s.pnl_net}`)
  const parts = s.spread_capture + s.inventory_pnl - s.maker_fees - s.eod_walk_cost - s.eod_taker_fee
  assert.ok(Math.abs(parts - s.pnl_net) < 1e-6, `${name}: decomposition`)
  for (let i = 0; i < r.trace.length; i += TRACE_COLS) {
    const bid = r.trace[i + TRACE.bid_ticks], ask = r.trace[i + TRACE.ask_ticks]
    assert.ok(!(bid >= ask), `${name}: crossed quotes`)
  }
}

const cases = {
  default: base,
  front_fast: { ...base, gamma: 0.0001, latency_us: 0, cancel_model: CANCEL_MODELS.front, order_notional: 5000, q_max_units: 10 },
  back_slow_free: { ...base, gamma: 0.01, latency_us: 20000, cancel_model: CANCEL_MODELS.back, maker_bps: 0 },
  signal: { ...base, alpha: 1 },
  wide: { ...base, extra_half_spread_bps: 0.3 },
}
const fresh = await make()
const hashes = new Set()
for (const [name, p] of Object.entries(cases)) {
  const a = e.run(p)
  checkAccounting(a, name)
  const h = hash(a)
  assert.equal(hash(e.run(p)), h, `${name}: second run differs`)
  hashes.add(h)
  console.log(`${name}: ${a.summary.fills} fills, ${a.wall_ms.toFixed(0)} ms, ${h.slice(0, 12)}`)
}
// A fresh instance, in reverse order, must give the same results: no state leaks between runs.
for (const p of Object.values(cases).reverse()) assert.ok(hashes.has(hash(fresh.run(p))), 'fresh instance differs')
assert.equal(hashes.size, Object.keys(cases).length, 'parameters have no effect')
assert.throws(() => e.run({ ...base, gamma: NaN }))
assert.throws(() => e.run({ ...base, warmup_min: 60 }))
assert.throws(() => e.run({ ...base, extra_half_spread_bps: -1 }))
assert.throws(() => e.loadSlice(new Uint8Array(100)))
assert.throws(() => e.run(base), 'a failed load leaves no slice behind')
console.log('deterministic, accounting consistent, bad input refused')

// --- the settings shown on the site
{
  const c = JSON.parse(readFileSync(join(site, '../configs/as_default.json'), 'utf8'))
  assert.deepEqual(DEFAULTS, {
    extra_half_spread_bps: c.as.extra_half_spread_ticks, maker_bps: c.exec.maker_bps, gamma: c.as.gamma, latency_us: c.exec.entry_latency_us,
    order_notional: c.as.order_notional, q_max_units: c.as.q_max_units, cancel_model: CANCEL_MODELS[c.exec.cancel_model], alpha: c.as.alpha,
  })
  assert.equal(c.exec.taker_bps, 5)
  for (const p of PARAMS) assert.ok(p.grid.includes(DEFAULTS[p.key]) && p.name && p.unit && p.what && p.effect && p.tradeoff, p.key)
  for (const s of [...PRESETS.map((p) => ({ ...DEFAULTS, ...p.set })), everything]) assert.deepEqual(fromQuery(toQuery(s)), s, 'link round trip')
  assert.equal(toQuery(DEFAULTS), '')
  assert.deepEqual(fromQuery('?width=1e9&fee=abc&gamma=&cancels=sideways&other=1'), DEFAULTS, 'bad links fall back to the defaults')
}

// --- what the site says about each setting. Each text is repeated here, so it cannot change
// without its check; each check uses a run at every value of the slider, the others at default.
{
  const cache = new Map()
  const run = (o) => {
    const k = JSON.stringify(o)
    if (!cache.has(k)) cache.set(k, fresh.run({ ...base, ...o }))
    return cache.get(k)
  }
  const says = (key, text, check) => {
    assert.equal(PARAM[key].effect, text, `${key}: the text changed; change its check too`)
    const rows = PARAM[key].grid.map((v) => [v, run({ [key]: v })])
    check((get) => rows.map(([v, r]) => get(r, v)), (v) => run({ [key]: v }))
    console.log(`statement holds over ${rows.length} runs: ${PARAM[key].name}`)
  }
  const up = (a) => a.every((v, i) => !i || v > a[i - 1])
  const down = (a) => a.every((v, i) => !i || v < a[i - 1])
  const fills = (r) => r.summary.fills
  const fixed = (d) => (v) => v.toFixed(d)

  says('extra_half_spread_bps', 'Fewer fills at every step: 568 at 0, 75 at 0.5 bp, none at 3 bp. Each unit traded earns more up to 1 bp (past that, three fills or fewer are left), yet the total earned from the spread falls after 0.1 bp.', (all, at) => {
    assert.ok(down(all(fills)))
    assert.deepEqual([0, 0.5, 3].map((v) => fills(at(v))), [568, 75, 0])
    const one = PARAM.extra_half_spread_bps.grid.indexOf(1)
    const per = all((r) => r.summary.spread_capture / r.traded)
    assert.ok(up(per.slice(0, one + 1)) && per[one + 1] < per[one])
    assert.ok(all(fills).slice(one + 1).every((v) => v <= 3))
    assert.ok(down(all((r) => r.summary.spread_capture).slice(1)))
    assert.ok(at(0.1).summary.spread_capture > at(0).summary.spread_capture)
  })
  says('maker_bps', 'The fills do not change at all, because this quoter ignores its fee. The cost rises in exact proportion.', (all, at) => {
    const same = (r) => createHash('sha256').update(new Uint8Array(r.fills.map((v, i) => (i % FILL_COLS === FILL.fee ? 0 : v)).buffer)).digest('hex')
    assert.equal(new Set(all(same)).size, 1)
    const unit = at(1).summary.maker_fees
    all((r, v) => assert.ok(Math.abs(r.summary.maker_fees - v * unit) < 1e-9))
    all((r, v) => assert.ok(Math.abs(r.summary.maker_fees - (r.traded * v) / 1e4) < 1e-6))
  })
  says('gamma', 'The average position falls at every step, from 2.7 orders to 0.2. Fills rise at first, up to γ = 0.002, then fall to 18 at 0.1.', (all, at) => {
    const pos = all((r) => r.avg_position)
    assert.ok(down(pos))
    assert.deepEqual([pos[0], pos.at(-1)].map(fixed(1)), ['2.7', '0.2'])
    const k = PARAM.gamma.grid.indexOf(0.002)
    assert.ok(up(all(fills).slice(0, k + 1)) && down(all(fills).slice(k)))
    assert.equal(fills(at(0.1)), 18)
  })
  says('latency_us', 'No steady trend up to 100 ms: 561 to 614 fills. Beyond that, more quotes are refused on arrival (93 at 5 ms, 393 at 500 ms) and fills drop to 445.', (all, at) => {
    const low = all(fills).slice(0, PARAM.latency_us.grid.indexOf(100000) + 1)
    assert.deepEqual([Math.min(...low), Math.max(...low)], [561, 614])
    assert.ok(!up(low) && !down(low))
    const rej = (v) => at(v).summary.rej_post_only
    assert.deepEqual([5000, 500000].map(rej), [93, 393])
    assert.ok(up([100000, 200000, 500000].map(rej)) && down([100000, 200000, 500000].map((v) => fills(at(v)))))
    assert.equal(fills(at(500000)), 445)
  })
  says('order_notional', 'The result per unit traded stays the same within 2%, so gains and losses scale with size. The cap binds at 10,000.', (all, at) => {
    const per = all((r) => r.summary.pnl_net / r.traded)
    assert.ok(Math.max(...per) / Math.min(...per) > 0.98 && Math.min(...per) / Math.max(...per) < 1.02)
    assert.ok(up(all((r) => r.traded)) && up(all((r) => -r.summary.pnl_net)))
    const s = at(10000).summary
    assert.equal(s.order_size_lots, Math.floor(0.05 * s.median_touch_lots))
    assert.ok(at(5000).summary.order_size_lots < s.order_size_lots)
  })
  says('q_max_units', 'More fills and a larger peak position up to 8 orders. Above 8 the fills stay the same, because the position never reaches 7 orders.', (all, at) => {
    assert.ok(up(all(fills).slice(0, -1)) && up(all((r) => r.summary.max_abs_q_lots).slice(0, -1)))
    const peak = (v) => at(v).summary.max_abs_q_lots / at(v).summary.order_size_lots
    const noId = (r) => r.fills.filter((_, i) => i % FILL_COLS !== FILL.order_id) // one more quote is sent, so ids shift
    for (const v of [8, 10, 20]) {
      assert.ok(peak(v) < 7)
      assert.deepEqual(noId(at(v)), noId(at(8)))
    }
  })
  says('cancel_model', 'From back to uniform to front, fills rise from 557 to 568 to 613.', (all) => assert.deepEqual(all(fills), [557, 568, 613]))
  says('alpha', 'Quotes are replaced more often at every step, 2,091 to 7,534. The loss on inventory halves by α = 3, but fills and fees rise: the net result is best at α = 1.', (all, at) => {
    const sent = all((r) => r.summary.quotes_placed)
    assert.ok(up(sent))
    assert.deepEqual([sent[0], sent.at(-1)], [2091, 7534])
    assert.equal((at(3).summary.inventory_pnl / at(0).summary.inventory_pnl).toFixed(1), '0.5')
    assert.ok(fills(at(3)) > fills(at(0)) && at(3).summary.maker_fees > at(0).summary.maker_fees)
    const net = all((r) => r.summary.pnl_net)
    assert.equal(PARAM.alpha.grid[net.indexOf(Math.max(...net))], 1)
  })

  // Other statements: "about 0.24 bp" (extra width), Figure 2's caption, the steps of the guide.
  const d = run({})
  let w = 0, n = 0
  for (let i = 0; i < d.trace.length; i += TRACE_COLS) {
    const gap = d.trace[i + TRACE.ask_ticks] - d.trace[i + TRACE.bid_ticks]
    if (gap === gap) { w += gap / 2 / d.trace[i + TRACE.mid_ticks]; n++ }
  }
  assert.equal(((w / n) * 1e4).toFixed(2), '0.24')
  const times = d.summary.maker_fees / d.summary.spread_capture
  assert.ok(times > 9.5 && times < 11.5, 'fees are about ten times the spread earned')
  const free = (o) => run({ maker_bps: 0, ...o })
  assert.ok(free({ order_notional: 5000 }).traded > 4 * free({}).traded)
  assert.ok(free({ gamma: 1e-2 }).avg_position < free({}).avg_position / 2)
  assert.ok(Math.abs(free({ alpha: 3 }).summary.inventory_pnl) < Math.abs(free({ alpha: 1 }).summary.inventory_pnl))
  assert.ok(Math.abs(free({ alpha: 1 }).summary.inventory_pnl) < Math.abs(free({}).summary.inventory_pnl))
  // The fee does not change the fills, so the fee that the reading calls break-even must give a zero result.
  for (const r of cache.values()) {
    if (!r.summary.fills) continue
    if (r.summary.fills >= 30) assert.ok(r.summary.adverse_1s < 0, 'the price moves against fresh fills')
    const be = breakEvenFee(r)
    if (Math.abs(be) < 100) assert.ok(Math.abs(fresh.run({ ...r.params, maker_bps: be }).summary.pnl_net) < 1e-6, 'break-even fee')
  }
  // The reading agrees with the accounts in every run.
  for (const r of cache.values()) {
    const t = explain(r)
    assert.ok(Math.abs(PARTS.reduce((a, p) => a + p.get(r.summary), 0) - r.summary.pnl_net) < 1e-6)
    assert.ok(t.head.startsWith(r.summary.fills === 0 ? 'No trade' : r.summary.pnl_net >= 0 ? 'Made' : 'Lost'))
    assert.ok(![t.head, t.next, ...t.lines].some((x) => /NaN|undefined|Infinity/.test(x)))
  }
  // The comparison names the right direction and a part that moved the same way.
  for (const r of cache.values()) {
    const t = compare(r, d), x = r.summary.pnl_net - d.summary.pnl_net
    assert.ok(t.startsWith(Math.abs(x) < 0.05 ? 'The same result' : `${Math.abs(x).toLocaleString('en-US', { minimumFractionDigits: 1, maximumFractionDigits: 1 })} ${x > 0 ? 'better' : 'worse'}`), t)
    const part = PARTS.map((p) => p.get(r.summary) - p.get(d.summary)).sort((a, b) => (b - a) * x)[0]
    assert.ok(Math.abs(x) < 0.05 || (part * x > 0 && t.includes(part > 0 === t.includes('brought in') ? 'more' : 'less')), t)
  }
  console.log(`${cache.size} runs: reading and break-even fee agree with the accounts`)
}

const at = process.argv.indexOf('--native')
if (at > 0) {
  const root = resolve(process.argv[at + 1])
  for (const run of readdirSync(root).filter((d) => existsSync(join(root, d, 'summary.json')))) {
    const j = JSON.parse(readFileSync(join(root, run, 'summary.json'), 'utf8'))
    const c = JSON.parse(readFileSync(join(root, run, 'config.json'), 'utf8'))
    assert.equal(j.events, manifest.n_events, `${run}: other slice`)
    assert.equal(c.exec.entry_latency_us, c.exec.cancel_latency_us)
    const r = fresh.run({
      gamma: c.as.gamma, latency_us: c.exec.entry_latency_us, maker_bps: c.exec.maker_bps, order_notional: c.as.order_notional,
      q_max_units: c.as.q_max_units, cancel_model: CANCEL_MODELS[c.exec.cancel_model], alpha: c.as.alpha, warmup_min: c.warmup_min,
      extra_half_spread_bps: c.as.extra_half_spread_bps ?? 0,
    })
    const s = r.summary
    const pairs = {
      start_ts_us: j.start_ts_us, end_ts_us: j.end_ts_us, pnl_net: j.pnl.net, spread_capture: j.pnl.spread_capture,
      inventory_pnl: j.pnl.inventory, maker_fees: j.pnl.maker_fees, eod_walk_cost: j.pnl.eod_walk_cost,
      eod_taker_fee: j.pnl.eod_taker_fee, adverse_1s: j.pnl.adverse_selection_1s, fees_total: j.pnl.fees_total, fills: j.fills,
      fill_qty_lots: j.fill_qty_lots, max_abs_q_lots: j.max_abs_q_lots, order_size_lots: j.sizing.order_size_lots,
      q_max_lots: j.sizing.q_max_lots, median_touch_lots: j.sizing.median_touch_lots, k_fit: j.calibration.k_fit,
      k_used: j.calibration.k_used, decisions: j.orders.decisions, quotes_placed: j.orders.placed,
      rej_post_only: j.orders.rej_post_only, signal_decisions: j.orders.decisions_with_signal,
    }
    const bad = Object.entries(pairs).filter(([k, v]) => !Object.is(s[k] + 0, v + 0))
    assert.deepEqual(bad.map(([k, v]) => `${k}: native ${v}, wasm ${s[k]}`), [], run)
    const rows = readFileSync(join(root, run, 'fills.csv'), 'utf8').trim().split(/\r?\n/).slice(1).map((l) => l.split(','))
    assert.equal(rows.length * FILL_COLS, r.fills.length, `${run}: fill rows`)
    const src = ['none', 'trade', 'cross', 'reflected', 'liquidation']
    rows.forEach((w, i) => {
      const f = r.fills.subarray(i * FILL_COLS, (i + 1) * FILL_COLS)
      const mine = [f[0], f[1], f[2], f[3] ? 'sell' : 'buy', f[4], f[5], f[6].toFixed(8), w[7], f[8].toFixed(1), f[9].toFixed(1), f[10]]
      assert.equal(mine.join(), w.join(), `${run}: fill ${i}`)
      assert.equal(src[f[7]], w[7].toLowerCase(), `${run}: fill source ${i}`)
    })
    // 1-min series: equity is sampled before the decision at the same grid time, as in the trace.
    const trace = new Map()
    for (let i = 0; i < r.trace.length; i += TRACE_COLS) trace.set(r.trace[i], r.trace.subarray(i, i + TRACE_COLS))
    const pnl = readFileSync(join(root, run, 'pnl_1min.csv'), 'utf8').trim().split(/\r?\n/).slice(1).map((l) => l.split(',').map(Number))
    let matched = 0
    for (const w of pnl) {
      const t = trace.get(w[0])
      if (!t) continue // the final sample is at the last event, off the grid
      assert.ok(Math.abs(t[TRACE.equity] - w[1]) < 1.1e-6 && t[TRACE.position_lots] === w[3], `${run}: series at ${w[0]}`)
      matched++
    }
    assert.ok(matched >= pnl.length - 1)
    console.log(`native match: ${run}: ${Object.keys(pairs).length} summary values bit-equal, ${rows.length} fill rows, ${matched} series samples`)
  }
}
