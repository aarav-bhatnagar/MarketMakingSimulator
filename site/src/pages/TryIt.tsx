import { lazy } from 'react'
import { Figure, LazyFigure } from '../components/Figure'
import { useManifest } from '../sim/client'

const SimRunner = lazy(() => import('../figures/SimRunner'))

/** The C++ engine in the browser, on the synthetic market in public/demo. */
export function TryIt() {
  const manifest = useManifest()
  return (
    <section id="try" className="band" aria-labelledby="try-h">
      <span id="s8" className="anchor" />
      <div className="wrap sec try">
        <div className="try-head">
          <h2 id="try-h">Try it</h2>
          <p className="try-what">A market maker offers to buy just below the price and to sell just above it. Change how it trades; the engine reruns at once.</p>
          <p className="warn">Synthetic market, untuned settings: not evidence of performance.</p>
        </div>
        <Figure n={2} caption="The study’s C++ engine in your browser. At the default settings the fee costs about ten times what the quotes earn.">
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
