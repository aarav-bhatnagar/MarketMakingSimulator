import { Figure } from '../components/Figure'
import { Term } from '../components/Glossary'
import { ForPractitioners, Table } from '../components/Prose'
import { DetailPage } from '../components/Shell'
import { KNOWN } from '../data/known'
import { CancelModels, OrderLife } from '../figures/Execution'
import { pageHref } from '../lib/site'

export function Engine() {
  return (
    <DetailPage
      page="engine"
      headline="A fill has to be earned"
      summary={
        <>
          Exchange liquidity is rebuilt as individual orders, and our quotes queue behind them in price-time{' '}
          <Term k="queue">priority</Term>. <a href={pageHref('home', '#fig-5')}>Figure 5 of the overview</a> shows the queue at work.
        </>
      }
    >
      <section aria-labelledby="life-h">
        <div className="dsec">
          <h2 id="life-h">A cancelled quote can still be hit</h2>
          <p>
            Orders and cancels take 5 ms, with jitter, to reach the exchange. Until the cancel arrives, a trade can fill the old
            quote.
          </p>
        </div>
        <Figure n="2.1" caption="The life of one quote on the exchange clock. Widths are schematic.">
          <OrderLife />
        </Figure>
      </section>
      <section aria-labelledby="cm-h">
        <div className="dsec">
          <h2 id="cm-h">The main assumption: where cancels occur</h2>
          <p>
            The feed shows that size left a level, not which orders left. Uniform removal may move us forward too fast, so results
            will be rerun under all three models.
          </p>
        </div>
        <Figure n="2.2" caption="10 lots ahead of our order and 10 behind, after 5 are cancelled. Uniform is shown at its expected value.">
          <CancelModels />
        </Figure>
      </section>
      <section aria-labelledby="rules-h">
        <div className="dsec">
          <h2 id="rules-h">Rules and structures</h2>
          <p>Fees and closing costs are charged in full. The market’s reaction to our orders is not modelled.</p>
        </div>
        <div className="two">
          <Table
            title="Execution rules"
            columns={['Effect', 'Rule']}
            rows={[
              ['Fees', <><Term k="maker">Maker</Term> 2.0 bp, taker 5.0 bp; sensitivity runs at 0 and −0.5 bp.</>],
              ['Post-only', 'An order that would cross on arrival is rejected and counted.'],
              ['Order size', 'At most 5% of the median size at the best price.'],
              ['End of day', 'Closing a position pays the taker fee and the cost of walking the book.'],
            ]}
          />
          <Table
            title="Engine structures"
            columns={['Part', 'Choice', 'Cost']}
            rows={[
              ['Price levels', 'Dense ladder by tick, one FIFO list per level', 'O(1)'],
              ['Best price', 'Kept incrementally; bitmap of non-empty levels', 'amortised O(1)'],
              ['Cancel, modify', 'Order ID to pool index', 'O(1)'],
              ['Memory', 'Pre-allocated order pool', 'no steady-state allocation'],
            ]}
          />
        </div>
        <ForPractitioners title="Exact execution rules (SPEC §5)">
          <ul>
            <li>
              <b>Two clocks (A1-B1).</b> An order decided at local time t arrives at t + latency on the exchange clock. An event can
              fill it only if its exchange timestamp is at or after that arrival.
            </li>
            <li>
              <b>Size increases (A1-B3).</b> If our order arrived inside a depth batch, a time-weighted share of the added volume
              goes ahead of it. A pessimistic option puts all of it ahead.
            </li>
            <li>
              <b>Trades and depth (A1-B2).</b> A depth update already contains earlier trades. A trade the book has reflected is
              re-attributed from cancel to front-of-queue consumption, so volume is never counted twice.
            </li>
            <li>
              <b>Crossing without a print (A1-S2)</b> fills us as maker for the smaller of our size and the crossing size. The share
              of such fills is reported.
            </li>
            <li>
              <b>Random numbers (A1-S10)</b> are keyed by event, so both strategies see the same cancel draw for the same event. The
              Sharpe difference is reported over at least five seeds.
            </li>
            <li>
              The engine is checked against a <code>std::map</code> and <code>std::list</code> reference by randomised differential
              tests.
            </li>
            <li>
              L2 book reconstruction runs at {KNOWN.l2Throughput.text} {KNOWN.l2Throughput.unit}, I/O excluded. This is preliminary,
              will be re-measured, and is not the speed of the full simulator.
            </li>
          </ul>
        </ForPractitioners>
        <ForPractitioners title="The browser demonstration">
          <ul>
            <li>
              The matching engine, execution model and quoting loop are the same source files as in the study. On the synthetic
              market the WebAssembly build was bit-identical to the native one in four configurations.
            </li>
            <li>
              The market has 16 simulated minutes and 241,866 events (seed 11). The first 5 minutes set the order size and the
              fill-rate parameter k. Prices and sizes are in arbitrary units.
            </li>
            <li>
              The signal is a formula, not the trained model: 2 × (B − A) / (B + A) ticks, with B and A the sizes on the best five
              bid and ask levels. The market is built so that this imbalance has some predictive value.
            </li>
            <li>The quoter ignores its fee, so the maker fee changes profit but not the quotes.</li>
          </ul>
        </ForPractitioners>
      </section>
    </DetailPage>
  )
}
