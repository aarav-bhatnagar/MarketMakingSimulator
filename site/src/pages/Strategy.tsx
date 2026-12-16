import { lazy } from 'react'
import { Figure, LazyFigure } from '../components/Figure'
import { Term } from '../components/Glossary'
import { Equation, ForPractitioners, Table } from '../components/Prose'
import { DetailPage } from '../components/Shell'
import { pageHref } from '../lib/site'

const ForecastSurface3D = lazy(() => import('../figures/ForecastSurface3D'))
const BoostingAnimation = lazy(() => import('../figures/BoostingAnimation'))

export function Strategy() {
  return (
    <DetailPage
      page="strategy"
      headline="Where should the next quote sit?"
      summary={
        <>
          Too close to the price, and the orders fill just before it moves against them. Too far, and they rarely fill. A formula balances the two, and
          machine learning adds a view of the next second.
        </>
      }
    >
      <section aria-labelledby="mm-h">
        <div className="dsec">
          <h2 id="mm-h">The rule: lean away from what you hold</h2>
          <p>
            After buying, a market maker lowers both prices, so that the next fill is more likely to be a sale. Avellaneda and Stoikov derived by how
            much. The last term of r′ is where the forecast enters. <a href={pageHref('home', '#fig-6')}>Figure 6 of the overview</a> lets you move each part.
          </p>
        </div>
      <div className="eq-row">
      <Equation
        label="r prime equals s minus q gamma sigma squared tau, plus alpha s-hat s; delta equals gamma sigma squared tau plus two over gamma times the log of one plus gamma over k; bid and ask equal r prime minus and plus delta over two"
        lines={[
          <>
            r′ = s − q γ σ² τ <span className="accent">+ α ŝ s</span>
          </>,
          'δ = γ σ² τ + (2 / γ) ln(1 + γ / k)',
          'bid, ask = r′ ∓ δ / 2',
        ]}
      />
      <dl className="eq-key">
        <dt>s</dt><dd>mid-price</dd>
        <dt>q</dt><dd>inventory</dd>
        <dt>γ</dt><dd>risk aversion</dd>
        <dt>σ²</dt><dd>variance of the mid</dd>
        <dt>τ</dt><dd>horizon</dd>
        <dt>k</dt><dd>fill decay with distance</dd>
        <dt>ŝ</dt><dd>forecast return</dd>
        <dt>α</dt><dd>forecast weight</dd>
      </dl>
      </div>
      </section>
      <section aria-labelledby="imb-h">
        <div className="dsec">
          <h2 id="imb-h">The signal: who is waiting in the book</h2>
          <p>
            With 8 lots waiting to buy and 2 to sell, the <Term k="obi">imbalance</Term> is (8 − 2) / (8 + 2) = 0.6. The hypothesis, written down before
            any training: a high value makes a rise more likely, most of all when the spread is one <Term k="tick" />. The first half was right and the second was wrong. The effect is more than twice as strong at wider spreads, but those are under 1% of all
            moments. Even there, the average forecast stays under 1 <Term k="bp">bp</Term>, less than half the 2 bp fee.
          </p>
        </div>
        <Figure n="3.1" caption="Average forecast and average move of the next second, for BTC and ETH over the eight test days. Switch between the two: at a spread of one tick they almost coincide. Wider spreads are rare, so their averages are rougher. Run 20261216T135029Z_walkforward.">
          <LazyFigure ratio={2.1} label="Figure 3.1">
            <ForecastSurface3D />
          </LazyFigure>
        </Figure>
      </section>
      <section aria-labelledby="gb-h">
        <div className="dsec">
          <h2 id="gb-h">Stop before the model learns the noise</h2>
          <p>
            The model is <Term k="gbm">LightGBM</Term>: many small decision trees, each correcting the ones before.
            More trees always fit the training data better, but not new data.
          </p>
        </div>
        <Figure n="3.2" illustrative caption="Drag the loss chart to add trees: past the marked best point, error on held-out data rises again. Computed live on 120 synthetic points.">
          <LazyFigure ratio={2.1} label="Figure 3.2">
            <BoostingAnimation />
          </LazyFigure>
        </Figure>
      </section>
      <section aria-labelledby="feat-h">
        <div className="dsec">
          <h2 id="feat-h">Features look backwards only</h2>
          <p>Every 100 ms the model sees only what had already been received. The same C++ code computes the inputs for training and for trading.</p>
        </div>
        <Table
          title="Model inputs"
          columns={['Group', 'Features']}
          rows={[
            ['Imbalance', 'Bid against ask size over the top 1, 3, 5 and 10 levels; microprice minus mid'],
            ['Order flow', 'Order-flow imbalance over 100 ms, 1 s and 5 s'],
            ['Trades', 'Trade-flow imbalance, count and volume over 1 s, 5 s and 30 s'],
            ['State', 'Spread, realised volatility, recent returns, time of day'],
            ['Target', 'Log-return of the mid over the next second'],
          ]}
        />
        <ForPractitioners title="Quoting details (SPEC §6)">
          <ul>
            <li>
              σ is an EWMA of mid returns. k is fitted to the market’s own prints, λ(δ) = A·e<sup>−kδ</sup>, on the first 30 minutes
              of each day, which are never scored.
            </li>
            <li>
              The quote that would take |q| past q<sub>max</sub> is withdrawn. Quotes are rounded to ticks and never cross the best
              price.
            </li>
            <li>
              Requoting happens when the target moves by <code>requote_ticks</code> or the quote is older than{' '}
              <code>max_quote_age_ms</code>. Each requote loses queue position, so a flickering forecast has a cost.
            </li>
            <li>A forecast smaller than the tick rounding leaves the quotes in place.</li>
          </ul>
        </ForPractitioners>
        <ForPractitioners title="Rules against lookahead (SPEC §6.1, §7)">
          <ul>
            <li>
              The row at time T holds every event received at or before T and none after (A1-S5). In tests, changing later events
              never changes an earlier row.
            </li>
            <li>
              The features are bit-identical to an independent Python reference on a real hour, in all 25 columns.
            </li>
            <li>A forecast is applied no earlier than its timestamp plus a 1 ms model latency.</li>
            <li>
              Labels that cross a gap or the end of a day are dropped. Labels overlap tenfold, so standard errors of the information
              coefficient use HAC or block methods (A1-N1).
            </li>
            <li>The model used for tuning is the one traded, without a refit (A1-S7). Training is seeded and deterministic.</li>
          </ul>
        </ForPractitioners>
        <p className="refs">
          Avellaneda and Stoikov (2008), Quantitative Finance 8(3). Cont, Kukanov and Stoikov (2014). Gould and Bonart (2016). Ke et
          al. (2017), NeurIPS (LightGBM).
        </p>
      </section>
    </DetailPage>
  )
}
