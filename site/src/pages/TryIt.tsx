import { lazy, useEffect, useState } from 'react'
import { Figure, LazyFigure } from '../components/Figure'
import { LeadIn, Margin, SideNote } from '../components/Prose'
import { fetchManifest } from '../sim/slice'
import type { DemoManifest } from '../sim/types'

const SimRunner = lazy(() => import('../figures/SimRunner'))

/** §8: the C++ engine in the browser, on the synthetic market in public/demo. */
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
  const m = manifest === 'error' ? null : manifest

  return (
    <section id="s8" aria-labelledby="s8-h">
      <div className="wrap row sec-head">
        <article className="col-main">
          <div className="kicker-mono">§8</div>
          <h2 id="s8-h">Try it</h2>
          <LeadIn>
            The simulator can be run here, in the browser, on a synthetic market. Change a setting, press Run, and see what
            it does to fills, inventory and profit.
          </LeadIn>
          <p>
            The engine is the same C++ code as in the study, compiled to WebAssembly: the matching engine, the execution
            model and the quoting loop are the same source files. The market is synthetic, so the results are not evidence
            of performance. Recorded order books are not used because the data licence does not permit redistribution.
          </p>
          <p className="m0">
            The quoter does not take its fee into account, so changing the maker fee changes the profit but not the quotes.
            The other settings change which orders are placed and filled.
          </p>
        </article>
        <Margin>
          <SideNote title="Not a result." tone="risk">
            The market follows rules set by hand, and the strategy settings are untuned. Profit or loss here says nothing
            about real markets or about the question of this paper, which is left to §7.
          </SideNote>
          <SideNote title="The signal.">
            A formula, not the LightGBM model of §5. With B and A the sizes on the best {m?.signal.levels ?? 5} bid and ask
            levels, it forecasts a move of {m?.signal.coef_ticks ?? 2} × (B − A) / (B + A) ticks, using only the book
            already visible. The synthetic market is built so that this imbalance has some predictive value. With α = 0
            the strategy is plain Avellaneda–Stoikov.
          </SideNote>
        </Margin>
      </div>
      <Figure
        n={9}
        howTo={
          <>
            The top panel shows the mid price with our working bid and ask; triangles mark our fills. The lower panels show
            inventory and profit over the whole run, with the window of the top panel shaded. Click or drag there to move
            the window.
          </>
        }
        caption={
          <>
            Interactive simulation on a synthetic market{m && <>: {m.minutes} simulated minutes, {m.n_events.toLocaleString('en-US')} events, seed {m.seed}</>}.
            The first {m?.warmup_min ?? 5} minutes, rounded up to a whole minute, are a warm-up that sets the order size and
            the fill-rate parameter k. Times count from the start of the simulated session. Prices and sizes are in
            arbitrary units, one tick being 0.1 bp of the starting price. Quotes are revised every 100 ms. The speed reported
            is measured on the reader's device and counts the warm-up events.
          </>
        }
      >
        {manifest === 'error' ? (
          <div className="fig-placeholder" style={{ aspectRatio: '1100 / 420' }} role="alert">
            <span>Could not load the synthetic market (demo/manifest.json).</span>
          </div>
        ) : m ? (
          <LazyFigure ratio={1100 / 420} label="Figure 9">
            <SimRunner manifest={m} />
          </LazyFigure>
        ) : (
          <div className="fig-placeholder" style={{ aspectRatio: '1100 / 420' }} role="img" aria-label="Figure 9 (loading)">
            <span>Loading figure…</span>
          </div>
        )}
      </Figure>
    </section>
  )
}
