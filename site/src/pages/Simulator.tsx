import { useState } from 'react'
import { Guide } from '../components/Guide'
import { Lab } from '../components/Lab'
import { ForPractitioners } from '../components/Prose'
import { DetailPage } from '../components/Shell'
import { StartButton } from '../figures/SimRunner'
import { autoStart, useManifest } from '../sim/client'

/** Guided steps, then a free lab. Both use the one engine of sim/client.ts. */
export function Simulator() {
  const manifest = useManifest()
  const [on, setOn] = useState(autoStart)
  return (
    <DetailPage
      page="simulator"
      headline="Run a market maker yourself"
      summary="Change one thing at a time and see what it does to the profit. Every change replays ten minutes of trading in the study’s C++ engine, here in your browser."
    >
      <p className="warn">Synthetic market, untuned settings: not evidence of performance.</p>
      {manifest === 'error' ? (
        <p role="alert">Could not load the synthetic market (demo/manifest.json).</p>
      ) : !manifest ? (
        <div className="fig-placeholder step-wait">Loading…</div>
      ) : !on ? (
        <div className="fig-placeholder step-wait">
          <StartButton manifest={manifest} onStart={() => setOn(true)} />
        </div>
      ) : (
        <>
          <Guide manifest={manifest} on={on} />
          <Lab manifest={manifest} on={on} />
          <ForPractitioners title="What the demonstration computes, and what it leaves out">
            <ul>
              <li>
                {manifest.minutes} simulated minutes, {manifest.n_events.toLocaleString('en-US')} order-book updates and trades, generated with seed{' '}
                {manifest.seed}. The first {manifest.warmup_min} minutes set the order size and the fill-rate parameter k; nothing is quoted then. No
                recorded data is used, because its licence does not permit publication.
              </li>
              <li>
                The result is marked to the mid-price. Spread earned is the distance of each fill from the mid at that moment; inventory is position times
                each change of the mid; the last position is closed against the book with the taker fee. The four parts are accumulated separately and
                checked against the cash account.
              </li>
              <li>
                The forecast is a formula, {manifest.signal.coef_ticks} × (B − A) / (B + A) ticks with B and A the sizes on the best {manifest.signal.levels}{' '}
                bid and ask levels, not the trained model. The generator ties that imbalance to the next price move.
              </li>
              <li>
                The market does not react to our orders. The statements under “About” hold for this market at the default settings; a test reruns the engine
                over each range to check them. They are not claims about BTC or ETH.
              </li>
            </ul>
          </ForPractitioners>
        </>
      )}
    </DetailPage>
  )
}
