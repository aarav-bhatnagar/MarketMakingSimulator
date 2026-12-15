import { lazy } from 'react'
import { Figure, LazyFigure } from '../components/Figure'
import { Term } from '../components/Glossary'
import { ForPractitioners, Stats, Table } from '../components/Prose'
import { DetailPage } from '../components/Shell'
import { KNOWN } from '../data/known'
import type { Dataset } from '../data/types'
import { useDataset } from '../lib/dataset'
import { pageHref } from '../lib/site'

const LatencyChart = lazy(() => import('../figures/LatencyChart'))

const pct = (x: number, d = 0) => (100 * x).toFixed(d) + '%'
const ms = (us: number) => (us / 1000).toFixed(1)

/** Every number below is computed from dataset.json. */
function stats(d: Dataset | null) {
  if (!d) return null
  const of = (s: string) => d.days.filter((x) => x.symbol === s)
  const del = (s: string) =>
    pct(of(s).reduce((a, x) => a + x.n_level_deletes, 0) / of(s).reduce((a, x) => a + x.n_book, 0))
  const p50 = d.days.map((x) => x.feed_latency_p50_us)
  return {
    trades: pct(d.totals.n_trades / d.totals.n_events, 1),
    delBtc: del('BTCUSDT'),
    delEth: del('ETHUSDT'),
    lo: ms(Math.min(...p50)),
    hi: ms(Math.max(...p50)),
    btc: of('BTCUSDT')[0],
    eth: of('ETHUSDT')[0],
  }
}

export function Data() {
  const ds = useDataset()
  const data = ds === 'error' ? null : ds
  const s = stats(data)
  return (
    <DetailPage
      page="data"
      headline="The market, replayed as it was received"
      summary={
        <>
          Tardis.dev’s free samples of Binance USDT-M perpetuals: every <Term k="book">order-book</Term> update and trade, stamped
          by the exchange and again on receipt. <a href={pageHref('home', '#fig-4')}>Figure 4 of the overview</a> shows the size of each day.
        </>
      }
    >
      <Stats
        items={[
          { v: data ? `${(data.totals.n_events / 1e9).toFixed(2)} bn` : '…', k: 'events in total' },
          { v: s?.trades ?? '…', k: 'of events are trades' },
          { v: KNOWN.l2Validation.mismatches, k: `mismatches with a reference book in ${KNOWN.l2Validation.batchEnds} checks` },
        ]}
      />
      <section aria-labelledby="lat-h">
        <div className="dsec">
          <h2 id="lat-h">Information arrives late, by a varying amount</h2>
          <p>
            The median delay from exchange to receipt was {s?.lo ?? '…'} to {s?.hi ?? '…'} ms per day. The simulator replays the
            recorded timestamps instead of assuming a delay.
          </p>
        </div>
        <Figure n="1.1" caption="Feed latency and feed reconnects on each day, December 2024 to November 2025.">
          {ds === 'error' ? (
            <div className="fig-placeholder" style={{ aspectRatio: 3 }} role="alert">
              <span>Could not load data/dataset.json.</span>
            </div>
          ) : data ? (
            <LazyFigure ratio={3.6} label="Figure 1.1">
              <LatencyChart dataset={data} />
            </LazyFigure>
          ) : (
            <div className="fig-placeholder" style={{ aspectRatio: 3.6 }} role="img" aria-label="Figure 1.1 (loading)" />
          )}
        </Figure>
      </section>
      <section aria-labelledby="clean-h">
        <div className="dsec">
          <h2 id="clean-h">Gaps stay gaps</h2>
          <p>Nothing is interpolated. While the feed is down, the simulated strategy is out of the market.</p>
        </div>
        <Table
          title="Data rules"
          columns={['Issue', 'Rule']}
          rows={[
            ['Reconnects', 'The book is rebuilt from each new snapshot. Inside a gap our orders are cancelled, nothing fills and no features are sampled.'],
            ['Two clocks', 'Decisions use receipt time. Orders meet the market on exchange time.'],
            ['Separate days', 'Days are a month apart and simulated on their own. Change between months is part of what is measured.'],
            ['Deleted levels', `${s?.delBtc ?? '…'} of BTC and ${s?.delEth ?? '…'} of ETH book updates remove a price level outright.`],
            ['Price grid', <>One <Term k="tick" /> is {s?.btc.tick_size ?? '…'} for BTC and {s?.eth.tick_size ?? '…'} for ETH. One lot is {s?.btc.lot_size ?? '…'} of either coin.</>],
          ]}
        />
        <ForPractitioners title="What has been verified">
          <ul>
            <li>
              The fast L2 book equals a <code>std::map</code> reference at all {KNOWN.l2Validation.batchEnds} batch ends of the{' '}
              {KNOWN.l2Validation.days} symbol-days, in best prices and the top ten levels.
            </li>
            <li>
              A gap runs from the last ordinary book row before a mid-day snapshot to the end of that snapshot block (A1-S4).
              Windowed features reset at every block.
            </li>
            <li>
              Gaps are found by an offline scan, so gap cancels are optimistic: a live system would not know at once that it was
              disconnected.
            </li>
          </ul>
        </ForPractitioners>
        {data && (
          <details className="pract">
            <summary>All {data.totals.symbol_days} symbol-days as a table</summary>
            <Table
              title="Converted symbol-days"
              columns={['Day', 'Events', 'Trades', 'Latency p50, ms', 'p99, ms', 'Reconnects']}
              mono
              rows={data.days.map((d) => [
                `${d.symbol.slice(0, 3)} ${d.date}`,
                d.n_events.toLocaleString('en-US'),
                d.n_trades.toLocaleString('en-US'),
                ms(d.feed_latency_p50_us),
                ms(d.feed_latency_p99_us),
                d.snapshot_blocks - 1,
              ])}
            />
          </details>
        )}
      </section>
    </DetailPage>
  )
}
