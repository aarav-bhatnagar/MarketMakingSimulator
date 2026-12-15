import { lazy } from 'react'
import { Figure, LazyFigure } from '../components/Figure'
import { Term } from '../components/Glossary'
import { Equation, ForPractitioners, Table } from '../components/Prose'
import { DetailPage } from '../components/Shell'
import { pageHref } from '../lib/site'

const BoostingAnimation = lazy(() => import('../figures/BoostingAnimation'))
const ImbalanceSurface3D = lazy(() => import('../figures/ImbalanceSurface3D'))

export function Strategy() {
  return (
    <DetailPage
      page="strategy"
      headline="Same quoting rule, one added forecast"
      summary={
        <>
          Both strategies quote around a reservation price r. The learned variant shifts it by ŝ, a forecast of the next second’s
          return. <a href={pageHref('home', '#fig-6')}>Figure 6 of the overview</a> lets you move each parameter.
        </>
      }
    >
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
      <section aria-labelledby="imb-h">
        <div className="dsec">
          <h2 id="imb-h">Queue imbalance should carry the signal</h2>
          <p>
            When more size waits to buy than to sell, the price tends to rise. We expect the effect to be strongest at a one-tick{' '}
            <Term k="spread" />, a hypothesis stated before training.
          </p>
        </div>
        <Figure n="3.1" illustrative caption="The expected shape, not model output. The trained model’s own surface will replace it.">
          <LazyFigure ratio={1.9} label="Figure 3.1">
            <ImbalanceSurface3D />
          </LazyFigure>
        </Figure>
      </section>
      <section aria-labelledby="gb-h">
        <div className="dsec">
          <h2 id="gb-h">Held-out error decides when to stop</h2>
          <p>
            The model is <Term k="gbm">LightGBM</Term>: many small trees, each fitted to the errors the others left. Training error
            keeps falling; error on unseen data does not.
          </p>
        </div>
        <Figure n="3.2" illustrative caption="Boosting computed live on 120 synthetic points. Drag the loss chart to change the number of trees.">
          <LazyFigure ratio={2.1} label="Figure 3.2">
            <BoostingAnimation />
          </LazyFigure>
        </Figure>
      </section>
      <section aria-labelledby="feat-h">
        <div className="dsec">
          <h2 id="feat-h">Features look backwards only</h2>
          <p>One C++ implementation serves both training and backtest, so the two cannot disagree. Rows are sampled every 100 ms.</p>
        </div>
        <Table
          title="Model inputs"
          columns={['Group', 'Features']}
          rows={[
            [<Term key="t" k="obi">Imbalance</Term>, 'Bid against ask size over the top 1, 3, 5 and 10 levels; microprice minus mid'],
            ['Order flow', 'Order-flow imbalance over 100 ms, 1 s and 5 s'],
            ['Trades', 'Trade-flow imbalance, count and volume over 1 s, 5 s and 30 s'],
            ['State', 'Spread, realised volatility, recent returns, time of day'],
            ['Target', 'Log-return of the mid over the next second'],
          ]}
        />
        <ForPractitioners title="Strategy details (SPEC §6)">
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
            <li>A forecast smaller than the tick rounding leaves the quotes in place. A spread skew β|ŝ| is an ablation only.</li>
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
            <li>The model that tuned α is the one traded, without a refit (A1-S7). Training is seeded and deterministic.</li>
          </ul>
        </ForPractitioners>
        <p className="refs">
          Avellaneda and Stoikov (2008), Quantitative Finance 8(3). Cont, Kukanov and Stoikov (2014). Gould and Bonart (2016). Ke et
          al. (2017), NeurIPS.
        </p>
      </section>
    </DetailPage>
  )
}
