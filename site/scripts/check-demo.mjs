// Guards what the site ships: the demo market must be the synthetic one. Recorded order-book
// data may not be redistributed (Tardis terms, clause 9.2). Used by the Vite build on public/
// and again on the output, and by test-sim.mjs. It checks the files, not only the manifest:
// the instrument name is read from the header inside the slice and the signal.
import { createHash } from 'node:crypto'
import { existsSync, readdirSync, readFileSync } from 'node:fs'
import { join } from 'node:path'
import { gunzipSync } from 'node:zlib'

const SYMBOL = 'SYNTHETIC'
const ALLOWED = ['demo/manifest.json', 'demo/signal.bin.gz', 'demo/slice.bin.gz']
const DATA_EXT = /\.(gz|bin|evt|sig|csv|parquet|npy|npz|zip|zst)$/i

/** Throws unless `root` (public/ or dist/) holds exactly the synthetic demo and no other data file. */
export function checkDemo(root) {
  const fail = (why) => {
    throw new Error(`demo data check failed in ${root}: ${why}`)
  }
  for (const f of readdirSync(root, { recursive: true })) {
    const p = String(f).replaceAll('\\', '/')
    if ((DATA_EXT.test(p) || /^(demo|sim)\/./.test(p)) && !ALLOWED.includes(p)) fail(`unexpected data file ${p}`)
  }
  const dir = join(root, 'demo')
  if (!existsSync(join(dir, 'manifest.json'))) fail('demo/manifest.json is missing')
  const m = JSON.parse(readFileSync(join(dir, 'manifest.json'), 'utf8'))
  if (m.source !== 'synthetic') fail(`manifest source is "${m.source}", not "synthetic"`)
  const read = (name) => {
    const b = readFileSync(join(dir, name))
    if (createHash('sha256').update(b).digest('hex') !== m.files?.[name]?.sha256) fail(`${name} does not match the manifest`)
    return gunzipSync(b)
  }
  const sym = (b, at) => b.toString('latin1', at, at + 16).replace(/\0+$/, '')
  // 8-byte container magic, then the .evt header, whose symbol is at byte 16.
  if (sym(read('slice.bin.gz'), 24) !== SYMBOL || m.symbol !== SYMBOL) fail('the slice is not the synthetic instrument')
  if (sym(read('signal.bin.gz'), 16) !== SYMBOL) fail('the signal is not for the synthetic instrument')
}
