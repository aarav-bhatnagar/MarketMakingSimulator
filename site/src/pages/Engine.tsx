import { Figure } from '../components/Figure'
import { Term } from '../components/Glossary'
import { ForPractitioners, Table } from '../components/Prose'
import { DetailPage } from '../components/Shell'
import { CancelModels, OrderLife } from '../figures/Execution'
import { pageHref } from '../lib/site'

export function Engine() {
  return (
    <DetailPage
      page="engine"
      headline="A fill has to be earned"
      summary={
        <>
          The other orders at each price are rebuilt one by one, and ours waits behind them under <Term k="queue">queue
          priority</Term>: best price first, then first come, first served. Whether waiting beats paying the spread depends on this being right.
        </>
      }
    >
      <section aria-labelledby="life-h">
        <div className="dsec">
          <h2 id="life-h">A cancelled quote can still be hit</h2>
          <p>
            Orders and cancels are assumed to take 5 ms to reach the exchange. Until the cancel arrives, a trade can fill the old
            quote.
          </p>
        </div>
        <Figure n="2.1" caption="The life of one order at the exchange. Losses hide in the red part: we no longer want the order, but it can still fill.">
          <OrderLife />
        </Figure>
      </section>
      <section aria-labelledby="cm-h">
        <div className="dsec">
          <h2 id="cm-h">The main assumption: where cancels occur</h2>
          <p>
            The data shows that size left a price, not which orders left. We cannot observe the answer, so any result will be rerun under all three
            assumptions. <a href={pageHref('simulator', '#step-6')}>Step 6 of the simulator</a> shows the effect.
          </p>
        </div>
        <Figure n="2.2" caption="Our order had 10 lots ahead and 10 behind, then 5 were cancelled. Depending on the assumption, 5 to 10 are still ahead.">
          <CancelModels />
        </Figure>
      </section>
      <section aria-labelledby="rules-h">
        <div className="dsec">
          <h2 id="rules-h">No free fills, no free exit</h2>
          <p>Fees and closing costs are charged in full. The market’s reaction to our orders is not modelled.</p>
        </div>
        <div className="two">
          <Table
            title="Execution rules"
            columns={['Effect', 'Rule']}
            rows={[
              ['Fees', <><Term k="maker">Maker</Term> 2.0 bp, taker 5.0 bp (<Term k="bp">bp</Term>: 0.01% of the value).</>],
              ['Late quotes', 'An order that would trade at once on arrival is refused and counted (post-only).'],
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
              <b>Random numbers (A1-S10)</b> are keyed by event, so two strategies see the same cancel draw for the same event. The
              comparison will be repeated over at least five seeds.
            </li>
          </ul>
        </ForPractitioners>
      </section>
    </DetailPage>
  )
}
