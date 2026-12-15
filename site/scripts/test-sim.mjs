#!/usr/bin/env node
// Checks the WebAssembly simulator on the synthetic demo market (npm --prefix site run test:sim):
// round trip of the events, the signal against its formula, determinism across runs and fresh
// instances, accounting, and input validation. With --native DIR it also compares every run
// directory in DIR, written by the native mmsim on the same market, exactly: all numbers in
// summary.json that the browser reports, every row of fills.csv, and pnl_1min.csv against the
// trace. Make them with
//   python -m mmml.synth_market --evt TMP/demo.evt
//   mmsim configs/as_default.json TMP/demo.evt --set /warmup_min=5 [--sig TMP/demo.sig] [--set ...] --out DIR
import assert from 'node:assert/strict'
import { createHash } from 'node:crypto'
import { existsSync, readdirSync, readFileSync } from 'node:fs'
import { join, resolve } from 'node:path'
import { fileURLToPath } from 'node:url'
import { gunzipSync } from 'node:zlib'
import { SimEngine } from '../src/sim/engine.ts'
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
const base = {
  gamma: 0.001, latency_us: 5000, maker_bps: 2, order_notional: 1000, q_max_units: 5, cancel_model: 0, alpha: 0,
  warmup_min: manifest.warmup_min,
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
assert.throws(() => e.loadSlice(new Uint8Array(100)))
assert.throws(() => e.run(base), 'a failed load leaves no slice behind')
console.log('deterministic, accounting consistent, bad input refused')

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
