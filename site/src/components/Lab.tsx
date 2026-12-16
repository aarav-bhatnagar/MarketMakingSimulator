import { useEffect, useState } from 'react'
import { Breakdown } from '../figures/Breakdown'
import { RangeChart } from '../figures/RangeChart'
import { RunChart } from '../figures/RunChart'
import { ChecksFailed } from '../figures/SimRunner'
import { REPO, pageHref } from '../lib/site'
import { useRange, useRun } from '../sim/client'
import { explain } from '../sim/explain'
import { DEFAULTS, PARAMS, PRESETS, fromQuery, nativeCommand, same, toQuery, type ParamKey } from '../sim/params'
import type { DemoManifest } from '../sim/types'
import { ParamControl, ParamNote } from './ParamControl'

function Copy({ text, label }: { text: () => string; label: string }) {
  const [done, setDone] = useState<string | null>(null)
  useEffect(() => {
    if (!done) return
    const id = window.setTimeout(() => setDone(null), 2500)
    return () => window.clearTimeout(id)
  }, [done])
  return (
    <button
      type="button"
      className="btn"
      onClick={() => {
        navigator.clipboard.writeText(text()).then(
          () => setDone('Copied'),
          () => setDone('Copy failed'),
        )
      }}
    >
      <span role="status">{done ?? label}</span>
    </button>
  )
}

/** Every setting, the reading of the run, and the effect of one setting over its whole range. */
export function Lab({ manifest, on }: { manifest: DemoManifest; on: boolean }) {
  const [s, setS] = useState(() => fromQuery(location.search))
  const [note, setNote] = useState<ParamKey | null>(null)
  const [focus, setFocus] = useState<ParamKey>('extra_half_spread_bps')
  const { runs, error } = useRun(s, manifest.warmup_min, on)
  const range = useRange(focus, s, manifest.warmup_min, on)
  const query = toQuery(s)
  useEffect(() => {
    if (location.search !== query) history.replaceState(null, '', location.pathname + query + (query ? '#lab' : location.hash))
  }, [query])
  // The lab is rendered after the manifest has loaded, too late for the browser to follow a #lab link itself.
  useEffect(() => {
    if (location.hash === '#lab') document.getElementById('lab')?.scrollIntoView()
  }, [])
  const set = (k: ParamKey, v: number) => {
    setS((o) => ({ ...o, [k]: v }))
    setFocus(k)
  }
  const now = runs?.now
  const reading = now && explain(now)
  const command = nativeCommand(s, manifest.warmup_min)
  const preset = PRESETS.find((p) => same({ ...DEFAULTS, ...p.set }, s))
  return (
    <section id="lab" aria-labelledby="lab-h">
      <div className="dsec">
        <h2 id="lab-h">Set up your own market maker</h2>
        <p>Change anything; the engine reruns and says where the result came from. “About” explains each setting and what it did here.</p>
      </div>
      <div className="lab-bar">
        <div className="seg-group" role="group" aria-label="Presets">
          {PRESETS.map((p) => (
            <button key={p.name} type="button" className="btn btn-seg" aria-pressed={preset === p} onClick={() => setS({ ...DEFAULTS, ...p.set })}>
              {p.name}
            </button>
          ))}
        </div>
        <p>{preset ? preset.note : 'Your own settings. The address of this page now holds them.'}</p>
        <Copy label="Copy link to this run" text={() => location.origin + location.pathname + query + '#lab'} />
      </div>
      <div className="lab">
        <div className="lab-controls">
          {PARAMS.map((p) => (
            <ParamControl key={p.key} param={p.key} value={s[p.key]} onChange={(v) => set(p.key, v)}>
              <ParamNote
                param={p.key}
                open={note === p.key}
                onToggle={(open) => {
                  setNote((o) => (open ? p.key : o === p.key ? null : o))
                  if (open) setFocus(p.key)
                }}
              />
            </ParamControl>
          ))}
        </div>
        <div className="lab-why">
          {now && reading ? (
            <>
              <div role="status">
                <p className="reading-head">{reading.head}</p>
                <ul className="reading">
                  {reading.lines.map((l) => (
                    <li key={l}>{l}</li>
                  ))}
                </ul>
                <p className="reading-next">
                  <b>Try next.</b> {reading.next}
                </p>
              </div>
              <Breakdown now={now.summary} prev={runs.prev?.summary ?? null} />
            </>
          ) : (
            <p>{error ? `The run failed: ${error}.` : 'Running…'}</p>
          )}
        </div>
        <div className="lab-chart">
          {now ? (
            <>
              <RunChart result={now} manifest={manifest} />
              <ChecksFailed s={now.summary} />
            </>
          ) : (
            <div className="fig-placeholder step-wait" />
          )}
        </div>
      </div>
      <div className="lab-range">
        <label>
          The whole range of{' '}
          <select value={focus} onChange={(e) => setFocus(e.target.value as ParamKey)}>
            {PARAMS.map((p) => (
              <option key={p.key} value={p.key}>
                {p.name.toLowerCase()}
              </option>
            ))}
          </select>
          , your other settings held fixed
        </label>
        <div className="lat-grid">
          <RangeChart param={focus} points={range} at={s[focus]} label="Net result" get={(o) => o.summary.pnl_net} digits={1} />
          <RangeChart param={focus} points={range} at={s[focus]} label="Fills" get={(o) => o.summary.fills} />
        </div>
        <p className="figure-caption">
          Shown for the setting you touched last. The best point here is fitted to one path of one market; <a href={pageHref('evaluation')}>the study</a> avoids
          that by choosing settings on one day and testing them on another.
        </p>
      </div>
      <details className="pract">
        <summary>Run these settings with the native program</summary>
        <div className="pract-body native">
          <p>
            After the build in the <a href={`${REPO}#quickstart-windows`}>quickstart</a>, from the repository folder in a Windows command prompt. The first
            two lines make the market; the last one prints the same fills and the same net result as this page
            {now ? ` (${now.summary.fills} fills, net ${now.summary.pnl_net.toFixed(4)})` : ''}.
          </p>
          <pre tabIndex={0} aria-label="Commands">{command.join('\n')}</pre>
          <Copy label="Copy commands" text={() => command.join('\r\n') + '\r\n'} />
        </div>
      </details>
    </section>
  )
}
