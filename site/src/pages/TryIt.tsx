import { lazy, useEffect, useState } from 'react'
import { Figure, LazyFigure } from '../components/Figure'
import { fetchManifest } from '../sim/slice'
import type { DemoManifest } from '../sim/types'

const SimRunner = lazy(() => import('../figures/SimRunner'))

/** The C++ engine in the browser, on the synthetic market in public/demo. */
export function TryIt() {
  const [manifest, setManifest] = useState<DemoManifest | null | 'error'>(null)
  useEffect(() => {
    let live = true
    fetchManifest(import.meta.env.BASE_URL)
      .then((m) => live && setManifest(m))
      .catch(() => live && setManifest('error'))
    return () => {
      live = false
    }
  }, [])

  return (
    <section id="try" className="band" aria-labelledby="try-h">
      <span id="s8" className="anchor" />
      <div className="wrap sec try">
        <div className="try-head">
          <h2 id="try-h">Try it</h2>
          <p className="warn">Synthetic market, untuned settings: not evidence of performance.</p>
        </div>
        <Figure
          n={2}
          caption="The study’s C++ engine, compiled to WebAssembly. The data licence does not permit publishing recorded order books."
        >
          {manifest === 'error' ? (
            <div className="fig-placeholder sim-empty" role="alert">
              <span>Could not load the synthetic market (demo/manifest.json).</span>
            </div>
          ) : manifest ? (
            <LazyFigure ratio={2} label="Figure 2" className="sim-empty">
              <SimRunner manifest={manifest} />
            </LazyFigure>
          ) : (
            <div className="fig-placeholder sim-empty" role="img" aria-label="Figure 2 (loading)">
              <span>Loading figure…</span>
            </div>
          )}
        </Figure>
      </div>
    </section>
  )
}
