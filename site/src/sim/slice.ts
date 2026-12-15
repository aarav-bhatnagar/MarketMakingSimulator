// Loading of the synthetic market that ships with the site (public/demo).
import { MANIFEST_VERSION, type DemoManifest } from './types.ts'

export async function fetchManifest(base: string): Promise<DemoManifest> {
  const r = await fetch(`${base}demo/manifest.json`)
  if (!r.ok) throw new Error(`demo/manifest.json: HTTP ${r.status}`)
  const m = (await r.json()) as DemoManifest
  if (m.version !== MANIFEST_VERSION || m.source !== 'synthetic') throw new Error('demo/manifest.json is not the expected synthetic market')
  return m
}

/** Fetches a .gz file; also accepts a server that already removed the gzip layer. */
export async function fetchGz(url: string): Promise<Uint8Array> {
  const r = await fetch(url)
  if (!r.ok) throw new Error(`${url}: HTTP ${r.status}`)
  const raw = new Uint8Array(await r.arrayBuffer())
  if (raw[0] !== 0x1f || raw[1] !== 0x8b) return raw
  const out = new Blob([raw]).stream().pipeThrough(new DecompressionStream('gzip'))
  return new Uint8Array(await new Response(out).arrayBuffer())
}
