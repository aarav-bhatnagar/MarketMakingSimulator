import { lazy, useEffect, useState } from 'react'
import { Figure, LazyFigure } from '../components/Figure'
import { Nav, type TocItem } from '../components/Nav'
import { Term } from '../components/Glossary'
import { Equation, ForPractitioners, LeadIn, Margin, NotebookEntry, Pending, SideNote, Table } from '../components/Prose'
import { KNOWN } from '../data/known'
import { DATASET_SCHEMA_VERSION, type Dataset } from '../data/types'
import Surface3D from '../figures/Surface3D'

// "Direction A: working paper" (D1Paper.dc.html), ported to React.
// Figure 1 is above the fold and bundled; figures 2-8 are code-split and
// mounted only when the reader approaches them.

const QueueTowers3D = lazy(() => import('../figures/QueueTowers3D'))
const QuoteExplorer = lazy(() => import('../figures/QuoteExplorer'))
const BoostingAnimation = lazy(() => import('../figures/BoostingAnimation'))
const ImbalanceSurface3D = lazy(() => import('../figures/ImbalanceSurface3D'))
const WalkForward = lazy(() => import('../figures/WalkForward'))
const BootstrapAnimation = lazy(() => import('../figures/BootstrapAnimation'))
const DataCity3D = lazy(() => import('../figures/DataCity3D'))

const REPO = 'https://github.com/aarav-bhatnagar/MarketMakingSimulator'

const TOC: TocItem[] = [
  { n: '1', title: 'The problem', body: 'Inventory risk, adverse selection, and why AS cannot see direction.' },
  { n: '2', title: 'Data', body: '24 days of tick-level Binance BTC and ETH order books; 2.66B events, reconnects and caveats.' },
  { n: '3', title: 'The matching engine', body: 'Price-time FIFO queues rebuilt from L2, O(1) cancel, pooled orders, latency.' },
  { n: '4', title: 'The quote', body: 'The Avellaneda–Stoikov reservation price and spread, and the one term the forecast adds.' },
  { n: '5', title: 'Learning the signal', body: 'Imbalance, OFI and trade-flow features; LightGBM, tree by tree.' },
  { n: '6', title: 'Evaluation', body: 'Walk-forward splits, equal tuning budgets, paired stationary block bootstrap.' },
  { n: '7', title: 'Results', body: 'Pending until milestone M8: Sharpe with intervals, ablations, where the edge disappears.' },
  { n: '8', title: 'Try it yourself', body: 'The same engine compiled to WebAssembly, with your parameters.' },
]

const PLANNED = [
  { n: 'R1', t: 'Out-of-sample net Sharpe, AS against AS + LightGBM, per symbol, with paired 95% intervals on ΔSharpe' },
  { n: 'R2', t: 'Cumulative net PnL and inventory across every test day' },
  { n: 'R3', t: 'Adverse selection: mid move after our fills, with and without the forecast' },
  { n: 'R4', t: 'Ablations: latency, fee scenarios, cancel-position model, feature groups' },
  { n: 'R5', t: 'The partial-dependence surface of the trained model, replacing Figure 6' },
  { n: 'R6', t: 'Engine benchmarks: book reconstruction throughput and add-order latency percentiles against v0' },
]

const LOG = [
  {
    d: '2026-12-14',
    t: 'L2 book validated; first throughput numbers',
    b: `${KNOWN.l2Validation.mismatches} mismatches against a std::map reference book at every one of ${KNOWN.l2Validation.batchEnds} batch ends over all ${KNOWN.l2Validation.days} days. Replay runs at ${KNOWN.l2Throughput.text} ${KNOWN.l2Throughput.unit} (I/O excluded), ${KNOWN.vsReference.text} the reference; ${KNOWN.l2Throughput.note}.`,
  },
  {
    d: '2026-12-14',
    t: 'All 24 symbol-days converted',
    b: '2.66B events across BTCUSDT and ETHUSDT. Feed reconnects found on several days (up to 7 snapshot blocks); the book is rebuilt at each.',
  },
  { d: '2026-12-14', t: 'Data source chosen: Tardis free samples', b: 'Full-resolution L2 data at no cost; the trade-off is non-contiguous monthly days.' },
  {
    d: '2026-12-14',
    t: 'GPU training ruled out, for now',
    b: 'The LightGBM 4.7 Windows wheel has no GPU learner. CPU trains 2M rows × 30 features × 200 rounds in 8.8 s.',
  },
  {
    d: '2026-12-14',
    t: 'Queues as real FIFOs',
    b: 'Replaced a statistical queue counter with an L3 matching engine: our quotes now wait behind reconstructed exchange orders.',
  },
  { d: '2026-12-14', t: 'One feature implementation', b: 'Features live only in C++, so training and backtest can never disagree.' },
]

function useDataset(): Dataset | null | 'error' {
  const [ds, setDs] = useState<Dataset | null | 'error'>(null)
  useEffect(() => {
    let live = true
    fetch(`${import.meta.env.BASE_URL}data/dataset.json`)
      .then((r) => (r.ok ? r.json() : Promise.reject(new Error(String(r.status)))))
      .then((j: Dataset) => {
        if (j.schema_version !== DATASET_SCHEMA_VERSION) throw new Error('dataset.json schema mismatch')
        if (live) setDs(j)
      })
      .catch(() => live && setDs('error'))
    return () => {
      live = false
    }
  }, [])
  return ds
}

const ms = (us: number) => (us / 1000).toFixed(1)

function DataFigure({ ds }: { ds: Dataset | null | 'error' }) {
  if (ds === 'error')
    return (
      <div className="fig-placeholder" style={{ aspectRatio: '1100 / 600' }} role="alert">
        <span>Could not load data/dataset.json.</span>
      </div>
    )
  if (!ds)
    return (
      <div className="fig-placeholder" style={{ aspectRatio: '1100 / 600' }} role="img" aria-label="Figure 2 (loading)">
        <span>Loading figure…</span>
      </div>
    )
  return (
    <LazyFigure ratio={1100 / 600} label="Figure 2">
      <DataCity3D dataset={ds} />
    </LazyFigure>
  )
}

const pct = (x: number, d = 0) => (100 * x).toFixed(d) + '%'

/** §2 prose numbers, computed from dataset.json (never typed in by hand). */
function dataStats(data: Dataset | null) {
  if (!data) return null
  const share = data.days.map((d) => d.n_trades / d.n_events)
  const del = (sym: string) => {
    const ds = data.days.filter((d) => d.symbol === sym)
    return ds.reduce((a, d) => a + d.n_level_deletes, 0) / ds.reduce((a, d) => a + d.n_book, 0)
  }
  const p50 = data.days.map((d) => d.feed_latency_p50_us)
  const p99 = data.days.map((d) => d.feed_latency_p99_us)
  return {
    eventsB: (data.totals.n_events / 1e9).toFixed(2),
    tradeLo: pct(Math.min(...share), 0),
    tradeHi: pct(Math.max(...share), 0),
    tradeAll: pct(data.totals.n_trades / data.totals.n_events, 1),
    delAll: pct(data.totals.n_level_deletes / data.totals.n_book, 0),
    delBtc: pct(del('BTCUSDT'), 0),
    delEth: pct(del('ETHUSDT'), 0),
    lat: `${ms(Math.min(...p50))}–${ms(Math.max(...p50))} ms per day and a p99 of ${ms(Math.min(...p99))}–${ms(Math.max(...p99))} ms`,
  }
}

export default function Paper() {
  const ds = useDataset()
  const data = ds && ds !== 'error' ? ds : null
  const st = dataStats(data)
  const L = (v: string | undefined) => v ?? '…'
  const symRow = (sym: string) => {
    const days = data?.days.filter((d) => d.symbol === sym) ?? []
    const first = days[0]
    return {
      tick: first ? String(first.tick_size) : '—',
      lot: first ? String(first.lot_size) : '—',
      n: days.length,
      range: days.length ? `${days[0].date.slice(0, 7)} to ${days[days.length - 1].date.slice(0, 7)}` : '—',
    }
  }
  const btc = symRow('BTCUSDT')
  const eth = symRow('ETHUSDT')

  return (
    <div className="paper" id="top">
      <a className="skip-link" href="#abstract">
        Skip to the abstract
      </a>
      <Nav toc={TOC} />

      <main>
        <section className="wrap hero">
          <div className="kicker-mono">WORKING PAPER · v0.3 · DECEMBER 2026</div>
          <h1>Learning to quote: order-book signals for Avellaneda–Stoikov market making</h1>
          <div className="byline">
            <span>Aarav Bhatnagar</span>
            <a href={`${REPO}/blob/main/docs/PROJECT.md`}>Design report</a>
            <a href={`${REPO}/blob/main/docs/RESEARCH.md`}>Research note</a>
            <a href={REPO}>Source code</a>
          </div>
        </section>

        <section id="abstract" className="wrap row abstract" aria-labelledby="abstract-h">
          <div className="col-main">
            <h2 id="abstract-h" className="label-caps">
              ABSTRACT
            </h2>
            <p className="m0">
              The classic Avellaneda–Stoikov market maker assumes the <Term k="mid">mid-price</Term> is unpredictable, so it keeps
              quoting into moves the <Term k="book">order book</Term> could have anticipated. We ask whether a{' '}
              <Term k="gbm">gradient-boosted</Term> forecast of the next second, learned from{' '}
              <Term k="obi">order-book imbalance</Term>, order flow and trade flow, reduces that{' '}
              <Term k="adverse">adverse selection</Term> enough to raise risk-adjusted profit <em>after</em>{' '}
              <Term k="latency">latency</Term>, <Term k="queue">queue position</Term> and fees. To answer it
              honestly we built an event-driven C++ simulator that replays real Binance BTC and ETH order books tick by
              tick, places our quotes in reconstructed FIFO queues, and evaluates every strategy <Term k="walkforward">walk-forward</Term>,
              with each test day traded exactly once.
            </p>
          </div>
          <aside className="keyresults" aria-labelledby="kr-h">
            <h2 id="kr-h" className="label-caps">
              KEY RESULTS
            </h2>
            <dl>
              <div>
                <dt className="kr-val">
                  <Pending until="M8">[X] → [Y]</Pending>
                </dt>
                <dd>
                  Out-of-sample net Sharpe, AS → AS + LightGBM, 95% CI [lo, hi] <span className="tag-pending">pending M8</span>
                </dd>
              </div>
              <div>
                <dt className="kr-val">
                  {KNOWN.l2Throughput.text} ev/s
                </dt>
                <dd>
                  L2 book reconstruction over 2.66B real BTC and ETH updates, I/O excluded; {KNOWN.vsReference.text} the{' '}
                  <span className="mono-inline">std::map</span> reference.{' '}
                  <span className="tag-prelim">{KNOWN.l2Throughput.note}</span>
                </dd>
              </div>
              <div>
                <dt className="kr-val">
                  <Pending until="M3">[b] ns</Pending>
                </dt>
                <dd>
                  p99 add-order latency, price-time matching engine <span className="tag-pending">pending M3</span>
                </dd>
              </div>
            </dl>
            <p className="kr-foot">
              Bracketed values are pending: filled only from logged runs. Preliminary values cite the M2 log in
              docs/PROJECT.md §10 and are re-measured at M9.
            </p>
          </aside>
        </section>

        <Figure
          n={1}
          lead={
            <p>
              Everything that follows happens inside the limit order book: the queue of resting orders to buy and to sell
              at each price. Figure 1 draws it as a surface.
            </p>
          }
          howTo={
            <>
              Across is price, with buyers (blue) on the left and sellers (vermilion) on the right; height is how much is
              waiting at each price; the surface recedes back in time. Drag to turn it and hover to read a point.
            </>
          }
          takeaway={<>Liquidity piles up near the mid and the valley between the two sides is the spread a market maker tries to earn.</>}
          caption={
            <>
              Depth of the limit order book as a surface: price across, time receding, resting size as height. Bids in
              blue, asks in vermilion, and the spread is the valley between them. Every result figure on this site will
              be drawn from the simulator's own replay; explanatory figures are marked illustrative. This render is
              illustrative until the data milestones land.
            </>
          }
        >
          <Surface3D />
        </Figure>

        <section id="contents" className="band" aria-labelledby="contents-h">
          <div className="wrap band-inner">
            <h2 id="contents-h" className="h2-plain">
              Contents
            </h2>
            <ol className="toc">
              {TOC.map((c) => (
                <li key={c.n}>
                  <a href={'#s' + c.n}>
                    <span className="toc-n">{c.n}</span>
                    <span>
                      <span className="toc-title">{c.title}</span>
                      <span className="toc-body">{c.body}</span>
                    </span>
                  </a>
                </li>
              ))}
            </ol>
          </div>
        </section>

        {/* §1 */}
        <section id="s1" className="wrap row sec" aria-labelledby="s1-h">
          <article className="col-main">
            <div className="kicker-mono">§1</div>
            <h2 id="s1-h">Why market makers get picked off</h2>
            <LeadIn>
              A market maker is like a shop that always offers to buy slightly cheaper and sell slightly dearer than the
              going price, and keeps the difference. It has two worries: being stuck with stock whose price then falls,
              and trading mostly with customers who know something it does not. This project asks whether a
              one-second forecast can help the shop step aside from the second kind of customer.
            </LeadIn>
            <p>
              A market maker earns the <Term k="spread">spread</Term> by standing ready on both sides of the{' '}
              <Term k="book">book</Term>, posting a <Term k="bidask">bid and an ask</Term>. Its two enemies are{' '}
              <Term k="inventory">inventory</Term>, a position that drifts against it, and{' '}
              <Term k="adverse">adverse selection</Term>: being filled precisely <em>because</em> someone better
              informed knows the price is about to move.
            </p>
            <p>
              Avellaneda and Stoikov solved the first problem elegantly. They quote around a reservation price that
              leans away from the side that would grow the position, with a spread set by risk aversion and how quickly
              fills thin out away from the mid.
            </p>
            <Equation
              label="r equals s minus q gamma sigma squared tau; r prime equals r plus alpha s-hat s"
              lines={[
                'r = s − q γ σ² τ',
                <>
                  r′ = r <span className="accent">+ α ŝ s</span>
                </>,
              ]}
            />
            <p className="m0">
              Their model has no view on direction, which leaves the second problem open. Our hypothesis is that a
              short-horizon forecast ŝ, added as one extra term, moves the quote that is about to be run over out of the
              way. Setting α = 0 recovers the original model exactly, so the comparison between the two is clean.
            </p>
            <ForPractitioners title="The two strategies, exactly as implemented (SPEC §6)">
              <ul>
                <li>
                  Rolling-horizon AS on the mid s with inventory q in lots: r = s − qγσ²τ, δ = γσ²τ + (2/γ)ln(1 + γ/k),
                  quotes r ± δ/2 rounded to ticks and never crossing the touch. σ is an EWMA of mid returns.
                </li>
                <li>
                  k is calibrated per day from the <em>market's</em> trade prints' distance to mid, λ(δ) = A·e<sup>−kδ</sup>,
                  fitted on that day's first 30 minutes only; that warm-up is never scored, and no trading is needed to
                  fit it.
                </li>
                <li>
                  AS + ML: r′ = r + αŝs, with ŝ the latest <em>visible</em> forecast (applied no earlier than its
                  timestamp plus a 1 ms model latency). α = 0 nests AS exactly. A spread skew β|ŝ| is an ablation, not
                  the primary arm.
                </li>
                <li>
                  Hard inventory limit |q| ≤ q<sub>max</sub> withdraws the quote that would add exposure. Inventory left
                  at the close pays the taker fee <em>plus</em> the cost of walking the replayed book, booked inside the
                  last 1-minute return so it enters the Sharpe series (A1-S9).
                </li>
              </ul>
            </ForPractitioners>
          </article>
          <Margin>
            <SideNote title="Note 1.">
              Avellaneda, M. &amp; Stoikov, S. (2008). High-frequency trading in a limit order book.{' '}
              <i>Quantitative Finance</i> 8(3).
            </SideNote>
            <SideNote title="Note 2.">
              Order-book imbalance predicts the next tick: Gould &amp; Bonart (2016); Cont, Kukanov &amp; Stoikov (2014).
            </SideNote>
            <SideNote title="What would falsify this?" tone="risk">
              A 95% interval on ΔSharpe that includes zero. We report the result either way.
            </SideNote>
          </Margin>
        </section>

        <section className="wrap sec-tail" aria-label="Table 1">
          <Table
            n={1}
            title="What the simulator models, and how"
            columns={[
              { label: 'Effect', width: '22%' },
              { label: 'Model in this work', width: '44%' },
              { label: 'Why it matters', width: '34%' },
            ]}
          >
            <tr>
              <th scope="row">Queue position</th>
              <td>Exchange liquidity rebuilt as L3 phantom orders; our quotes wait in FIFO behind them</td>
              <td>Touch-fill backtests overstate good fills</td>
            </tr>
            <tr>
              <th scope="row">Latency</th>
              <td>Orders and cancels arrive after a 5 ms ± jitter delay; feed latency from real timestamps</td>
              <td>Stale quotes are what get picked off</td>
            </tr>
            <tr>
              <th scope="row">Fees</th>
              <td>Binance USDT-M maker 2.0 bp, taker 5.0 bp; zero and rebate scenarios</td>
              <td>Comparable to the entire one-tick spread</td>
            </tr>
            <tr>
              <th scope="row">Inventory</th>
              <td>Hard limit, AS skew, end-of-day position charged an exit cost</td>
              <td>Prevents profits from hidden directional bets</td>
            </tr>
            <tr>
              <th scope="row">Evaluation</th>
              <td>Walk-forward; each test day traded once; paired stationary-bootstrap CIs</td>
              <td>Stops tuning on the answer</td>
            </tr>
          </Table>
        </section>

        {/* §2 */}
        <section id="s2" className="ruled" aria-labelledby="s2-h">
          <div className="wrap row sec-head">
            <article className="col-main">
              <div className="kicker-mono">§2</div>
              <h2 id="s2-h">Data</h2>
              <LeadIn>
                Think of the data as a flight recorder for the market: every change to the waiting buy and sell orders
                for Bitcoin and Ether, and every trade, on 24 separate days. Replaying it exactly lets us see what our
                strategy would have run into, moment by moment.
              </LeadIn>
              <p>
                The study uses the free full-resolution samples published by Tardis.dev for Binance USDT-M perpetual
                futures (prices move in <Term k="tick">ticks</Term>): BTCUSDT and ETHUSDT on the first day of each month from December 2024 to November 2025, 24
                symbol-days in all. Each day is every incremental order-book update and every trade, timestamped both by
                the exchange and on receipt.
              </p>
              <p>
                A converter turns the vendor CSVs into a compact binary event stream and writes a statistics file
                alongside each day. Across the 24 days that stream holds {L(st?.eventsB)} billion events. Trades are a
                small minority, {L(st?.tradeLo)}–{L(st?.tradeHi)} of events per day ({L(st?.tradeAll)} overall); the rest
                are book updates, of which about {L(st?.delAll)} delete a price level outright ({L(st?.delBtc)} for BTC,{' '}
                {L(st?.delEth)} for ETH).
              </p>
              <p className="m0">
                The days are not contiguous, and that shapes everything downstream. A model can only learn from earlier
                months and is tested on a later one, so regime change between months is part of what we measure rather
                than something to smooth over.
              </p>
              <ForPractitioners title="Data hygiene and what has been verified">
                <ul>
                  <li>
                    Two clocks per event: exchange time and local receipt time. Features and decisions use receipt time;
                    our orders meet the market on exchange time (see §3).
                  </li>
                  <li>
                    The L2 book matches a <span className="mono-inline">std::map</span> reference at every one of{' '}
                    {KNOWN.l2Validation.batchEnds} batch ends on all {KNOWN.l2Validation.days} days:{' '}
                    {KNOWN.l2Validation.mismatches} mismatches (PROJECT.md §6.1).
                  </li>
                  <li>
                    Reconnect gaps (A1-S4) run from the last ordinary book row before a mid-day snapshot to the end of
                    that snapshot block. Inside a gap our orders are cancelled, nothing fills and no features are
                    sampled; feature windows are reset at every snapshot block, and gap time per day is reported.
                  </li>
                  <li>
                    The C++ feature engine is bit-identical to an independent Python reference on a real hour (all 25
                    columns, max abs difference 0), and a perturbation test confirms that changing future events never
                    changes past rows (PROJECT.md, M6).
                  </li>
                </ul>
              </ForPractitioners>
            </article>
            <Margin>
              <SideNote title="Note 3.">
                Feed latency, exchange to receipt, has a median of about {L(st?.lat)}. The simulator replays it rather
                than assuming it away.
              </SideNote>
              <SideNote title="What could go wrong." tone="risk">
                Feed reconnects. Some days restart from a fresh snapshot several times (BTC 2025-05-01 has 6 snapshot
                blocks, 2025-10-01 has 7). The book is rebuilt at each one, and no feature window may straddle the gap.
              </SideNote>
            </Margin>
          </div>
          <Figure
            n={2}
            sub={{ n: '2.1', title: 'Sample composition' }}
            lead={
              <p>
                Figure 2 draws one bar for each symbol-day, read directly from the converter's statistics files, so the
                size of the sample and the gaps between its days are visible together.
              </p>
            }
            howTo={
              <>
                One bar per symbol-day, height = events that day. Hover a bar for that day's real statistics, click (or
                use Previous / Next day) to pin it, and drag to turn the view.
              </>
            }
            takeaway={
              <>
                {L(st?.eventsB)} billion events, but only 12 days per symbol, one per month: a lot of data for the
                engine, a small sample for the statistics.
              </>
            }
            caption={
              <>
                Dataset size for each symbol-day, from the converter's statistics files: events per day (book updates
                and trades) for BTCUSDT and ETHUSDT on the 1st of each month, Dec 2024 to Nov 2025, 2.66B events in
                total. The dark cap on each bar is the trade count on the same scale, about 3% of events.
              </>
            }
          >
            <DataFigure ds={ds} />
          </Figure>
          <div className="wrap sec-tail">
            <Table
              n={2}
              title="Instruments and sample"
              columns={[
                { label: 'Symbol', width: '22%' },
                { label: 'Tick size', width: '18%' },
                { label: 'Lot size', width: '18%' },
                { label: 'Days', width: '42%' },
              ]}
            >
              <tr>
                <th scope="row">BTCUSDT perpetual</th>
                <td className="mono">{btc.tick}</td>
                <td className="mono">{btc.lot}</td>
                <td>
                  {btc.n || '—'}, the 1st of each month, {btc.range}
                </td>
              </tr>
              <tr>
                <th scope="row">ETHUSDT perpetual</th>
                <td className="mono">{eth.tick}</td>
                <td className="mono">{eth.lot}</td>
                <td>{eth.n || '—'}, the same dates</td>
              </tr>
            </Table>
          </div>
        </section>

        {/* §3 */}
        <section id="s3" className="ruled" aria-labelledby="s3-h">
          <div className="wrap row sec-head">
            <article className="col-main">
              <div className="kicker-mono">§3</div>
              <h2 id="s3-h">The matching engine</h2>
              <LeadIn>
                When many people want to buy at the same price, the exchange serves them in order of arrival, like a
                queue at a counter. A realistic test must put our order at the back of that queue and fill it only once
                everyone ahead has been served or has walked away.
              </LeadIn>
              <p>
                A backtest that fills a quote whenever the price touches it is optimistic: in a real book the quote waits
                behind everyone who arrived first at that price. We therefore simulate the queue itself. The engine
                enforces price-time <Term k="queue">priority</Term>, and exchange liquidity from the L2 feed is rebuilt as phantom L3 orders
                that sit in FIFO queues alongside our own.
              </p>
              <p>
                Our order joins the <em>back</em> of its queue. Trades consume each queue from the front. When the feed
                shows that size has left a level without a trade, the engine removes phantom orders according to a
                cancel-position model, uniform over the queue by default, so a quote moves forward both through fills
                ahead of it and through cancellations. Orders and cancels from the strategy reach the engine after a 5 ms{' '}
                <Term k="latency">delay</Term> with jitter.
              </p>
              <p className="m0">
                The data structures follow from the workload: a dense price ladder indexed by tick, intrusive FIFO lists
                at each level, a map from order ID to pool index for O(1) cancels, and a pre-allocated order pool, so
                that an operation performs no allocations. A deliberately simple reference built on{' '}
                <span className="mono-inline">std::map</span> and <span className="mono-inline">std::list</span> serves
                as the baseline (v0) against which the engine is checked and timed.
              </p>
              <ForPractitioners title="Execution rules from the backtest audit (SPEC §5, A1)">
                <ul>
                  <li>
                    <b>Exchange-time matching (A1-B1).</b> An order decided at local time t arrives at t + latency on
                    the exchange clock. A market event can fill it only if its exchange timestamp is at or after that
                    arrival; a cancel takes effect only from its own arrival, so a &ldquo;cancelled&rdquo; order can
                    still be hit in the meantime. Fills are reported at the filling event's receipt time.
                  </li>
                  <li>
                    <b>Post-only (A1-S3).</b> Quotes are Binance GTX: an order that would cross at arrival is rejected
                    and counted, never given maker treatment.
                  </li>
                  <li>
                    <b>Size increases (A1-B3).</b> Depth diffs arrive batched; if our order arrived inside a batch
                    window, a time-weighted share of the added volume goes ahead of us. A pessimistic option puts all of
                    it ahead, and the share of fills that depends on this split is reported.
                  </li>
                  <li>
                    <b>Size decreases: the cancel-position model (A1-S1).</b> <code>uniform</code> (default,
                    volume-weighted and seeded, pro-rata in expectation), <code>front</code> (optimistic) and{' '}
                    <code>back</code> (pessimistic). Unit test: 10 lots ahead, us, 10 behind; a decrease of 5 leaves 5
                    ahead under front and 10 under back. Figure 3 lets you try all three.
                  </li>
                  <li>
                    <b>Trade/depth reconciliation (A1-B2).</b> A depth update already includes trades up to its exchange
                    time. A trade that the book has already reflected is re-attributed from cancel to front-of-queue
                    consumption, so volume is never counted twice and never moves us forward twice.
                  </li>
                  <li>
                    <b>Crossing without a print (A1-S2)</b> fills us as maker for min(our size, crossing size), and the
                    share of such fills is reported. Order size is capped at 5% of the median touch size, and we never
                    move the replayed book: no market impact beyond queue displacement, a stated limitation.
                  </li>
                  <li>
                    <b>Random numbers (A1-S10)</b> come from separate streams keyed on (seed, day, side, price, event),
                    so both arms see the same cancel draw for the same market event; ΔSharpe is reported over at least
                    five simulation seeds.
                  </li>
                </ul>
              </ForPractitioners>
            </article>
            <Margin>
              <SideNote title="Note 4.">
                Queue-position modelling from L2 data follows the approach discussed by Moallemi &amp; Yuan, and by the
                hftbacktest project's queue models.
              </SideNote>
              <SideNote title="Checked so far.">
                The L2 book that feeds the engine matches a <span className="mono-inline">std::map</span> reference
                book at every one of {KNOWN.l2Validation.batchEnds} batch ends across all {KNOWN.l2Validation.days}{' '}
                days: {KNOWN.l2Validation.mismatches} mismatches.
              </SideNote>
              <SideNote title="What could go wrong." tone="risk">
                The cancel-position model is an assumption. If cancels come mostly from the back of the queue, uniform
                removal moves us forward too fast and overstates fills, so the results will be re-run under front- and
                back-weighted variants.
              </SideNote>
            </Margin>
          </div>
          <Figure
            n={3}
            sub={{ n: '3.1', title: 'Queue dynamics' }}
            lead={
              <p>
                Figure 3 runs a small version of the queue mechanics described above. Our order waits at the best bid
                while trades, cancels and new orders arrive, and the cancel model can be switched between its three
                variants.
              </p>
            }
            howTo={
              <>
                Each block is one waiting order and the bottom of a tower is the front of its queue. Pause the flow and
                send one event at a time: a market sell eats from the bottom; a cancel removes an order wherever the
                chosen cancel model says. Watch the &ldquo;volume ahead&rdquo; number.
              </>
            }
            takeaway={
              <>
                Our fill depends on everyone ahead of us, and the cancel model decides how fast we move up. That is
                why every result will be re-run under the optimistic and pessimistic models.
              </>
            }
            caption={
              <>
                Illustrative simulation of price-time priority. Each block is a resting order. Our order (outlined)
                joins the back of the best-bid queue and moves forward as trades consume the queue from the front and
                orders ahead are cancelled, until it is filled.
              </>
            }
          >
            <LazyFigure ratio={1100 / 620} label="Figure 3">
              <QueueTowers3D />
            </LazyFigure>
          </Figure>
        </section>

        {/* §4 */}
        <section id="s4" className="ruled" aria-labelledby="s4-h">
          <div className="wrap row sec-head">
            <article className="col-main">
              <div className="kicker-mono">§4</div>
              <h2 id="s4-h">The quote</h2>
              <LeadIn>
                The quoting rule sets two prices: where we offer to buy and where we offer to sell. If we already own
                too much, we lower both, so that selling becomes easier and buying harder. The forecast adds one more
                nudge, towards where the price is expected to go.
              </LeadIn>
              <p>
                Both strategies share one quoting rule. The Avellaneda–Stoikov reservation price leans away from
                inventory: holding a long position <span className="mono-inline">q &gt; 0</span> pulls r below the mid,
                so the ask becomes more attractive and the bid less so. The total spread grows with risk aversion,
                volatility and the time remaining, plus a term set by how quickly fill intensity decays away from the
                mid.
              </p>
              <Equation
                label="delta equals gamma sigma squared tau plus two over gamma times the log of one plus gamma over k; bid and ask equal r prime minus and plus delta over two"
                lines={['δ = γ σ² τ + (2 / γ) ln(1 + γ / k)', 'bid, ask = r′ ∓ δ / 2']}
              />
              <p className="m0">
                The learned variant changes exactly one thing: it shifts the reservation price by α ŝ s, where ŝ is the
                forecast next-second log-return of the mid. A positive forecast lifts both quotes, so the ask that a
                rising market would have taken is moved out of the way. The spread is unchanged, which isolates the
                effect of the forecast from any change in how much the strategy charges for liquidity.
              </p>
              <ForPractitioners title="Quoting details that decide whether an edge survives">
                <ul>
                  <li>
                    Quotes are rounded to the tick grid and never cross the touch; they are post-only{' '}
                    <Term k="maker">maker</Term> orders. Fees: maker 2.0 <Term k="bp">bp</Term>, taker 5.0 bp, with
                    sensitivity runs at maker 0 and −0.5 bp.
                  </li>
                  <li>
                    Requoting happens when the target moves at least <code>requote_ticks</code> or the quote is older
                    than <code>max_quote_age_ms</code>. Each requote forfeits queue position, so a jittery forecast pays
                    for itself in lost priority.
                  </li>
                  <li>
                    γ and <code>requote_ticks</code> are tuned for both arms on the validation day; α is the only extra
                    parameter AS + ML gets, and the grid nests AS at α = 0.
                  </li>
                </ul>
              </ForPractitioners>
            </article>
            <Margin>
              <SideNote title="Note 5.">
                Quotes are rounded onto the tick grid (0.1 for BTC, 0.01 for ETH) after the shift, so a forecast smaller
                than half a tick can leave the quotes where they were.
              </SideNote>
              <SideNote title="What could go wrong." tone="risk">
                Moving a quote sends it to the back of a new queue. A forecast that makes the quote flicker can cost more
                in lost queue position than it saves in adverse selection.
              </SideNote>
            </Margin>
          </div>
          <Figure
            n={4}
            sub={{ n: '4.1', title: 'Response of the quotes to each parameter' }}
            lead={
              <p>
                Figure 4 applies the two equations above to an illustrative contract. Inventory, risk aversion, the
                forecast and its weight α each have a slider, and the quotes are recomputed on the tick grid as they move.
              </p>
            }
            howTo={
              <>
                The dotted line is the mid s, dashed is the AS reservation price r, solid is r′ after the forecast, and
                the blue and vermilion lines are our bid and ask. Move a slider and read the &ldquo;what just
                changed&rdquo; line.
              </>
            }
            takeaway={<>With α = 0 this is exactly Avellaneda–Stoikov; the forecast moves the centre of the quotes, never their width.</>}
            caption={
              <>
                Interactive explainer: the inventory skew moves the Avellaneda–Stoikov reservation price r, and the
                LightGBM forecast shifts it to r′ = r + αŝs. Bid and ask are then placed δ/2 either side on the tick
                grid. The contract, parameters and depth bars are illustrative, not replayed data.
              </>
            }
          >
            <LazyFigure ratio={1100 / 600} label="Figure 4">
              <QuoteExplorer />
            </LazyFigure>
          </Figure>
        </section>

        {/* §5 */}
        <section id="s5" className="ruled" aria-labelledby="s5-h">
          <div className="wrap row sec-head">
            <article className="col-main">
              <div className="kicker-mono">§5</div>
              <h2 id="s5-h">Learning the signal</h2>
              <LeadIn>
                We want a quick guess about whether the price will tick up or down in the next second. The best clue is
                often the queue itself: when far more people are waiting to buy than to sell, the price tends to rise. A
                machine-learning model combines many clues like that one.
              </LeadIn>
              <p>
                The forecast target is the mid-price log-return over the next second. The features describe the state of
                the book and the flow into it: <Term k="obi">order-book imbalance</Term> over the top 1, 3, 5 and 10 levels, the gap between
                microprice and mid, order-flow imbalance in the sense of Cont, Kukanov and Stoikov over 100 ms, 1 s and 5
                s, trade-flow imbalance over 1 s, 5 s and 30 s, the spread, realised volatility, recent returns and time
                of day.
              </p>
              <Equation
                label="OBI n equals the sum of bid sizes minus the sum of ask sizes over the top n levels, divided by their total"
                lines={[
                  <>
                    OBI<sub>n</sub> = (Σ bid<sub>n</sub> − Σ ask<sub>n</sub>) / (Σ bid<sub>n</sub> + Σ ask<sub>n</sub>)
                  </>,
                ]}
              />
              <p className="m0">
                Every feature is computed by the same C++ code during training and during the backtest. There is no
                second implementation that could drift out of step with the first.
              </p>
              <ForPractitioners title="Features, labels and the anti-lookahead rules (SPEC §6.1, §6.2, §7)">
                <ul>
                  <li>
                    <b>Sampling instant (A1-S5).</b> The row at grid time T (100 ms) is the state after every event
                    received at or before T and none after. The perturbation test changes a book row and a trade at T
                    + 1 µs and at exactly T; past rows must not move.
                  </li>
                  <li>
                    OFI is the Cont–Kukanov–Stoikov L1 measure evaluated at book batch ends and divided by mean L1 depth,
                    so it is scale-free across symbols. Windows are exact integer buckets; all windowed state resets at
                    every snapshot block.
                  </li>
                  <li>
                    <b>Labels</b> are the forward mid log-return over h = 1 s (5 s also evaluated), built in Python from
                    the mid at t + h. Labels that cross the day end or a reconnect gap are dropped. Overlapping labels
                    (10× at 1 s) mean IC standard errors use HAC or block methods (A1-N1).
                  </li>
                  <li>
                    <b>One model per fold (A1-S7).</b> LightGBM hyperparameters are fixed once on the dev days; per fold,
                    only early stopping and the α/γ/requote grid use the validation day, and the model that tuned α is
                    exactly the one traded. Training is seeded and deterministic.
                  </li>
                  <li>
                    The simulator never applies a prediction before its timestamp plus the model latency (1 ms default,
                    swept).
                  </li>
                </ul>
              </ForPractitioners>
            </article>
            <Margin>
              <SideNote title="Note 6.">
                Ke, G. et al. (2017). LightGBM: A highly efficient gradient boosting decision tree. <i>NeurIPS</i>. We use
                version 4.7 on CPU: 2M rows × 30 features × 200 rounds trains in 8.8 s.
              </SideNote>
              <SideNote title="What could go wrong." tone="risk">
                Lookahead. A rolling window that includes the event being labelled leaks the answer. Features are
                therefore computed strictly from events received before the decision time, using receipt timestamps
                rather than exchange ones.
              </SideNote>
            </Margin>
          </div>
          <Figure
            n={5}
            sub={{ n: '5.1', title: 'Gradient boosting' }}
            lead={
              <p>
                The model is <Term k="gbm">LightGBM</Term>, a gradient-boosted ensemble of shallow trees. Each new tree is
                fitted to the errors the ensemble still makes, which suits a target where most of the signal lives in a
                few nonlinear thresholds and interactions. The number of trees is chosen on held-out data, because
                training error keeps falling long after the forecast has stopped improving. Figure 5 builds a small
                ensemble live, one tree at a time.
              </p>
            }
            howTo={
              <>
                Left: grey dots are data and the blue step line is the model's current guess. Top right: the newest
                tree. Bottom right: error on the training data and on fresh data. Step through the trees, or drag on
                the loss chart.
              </>
            }
            takeaway={<>More trees always fit the training data better; only held-out data can say when to stop.</>}
            caption={
              <>
                Illustrative: gradient boosting on 120 synthetic points (next-second return against top-of-book
                imbalance). Each depth-2 tree fits the current residuals. Held-out error is lowest at about 25 trees and
                then rises while training error keeps falling. The boosting is computed live in the browser and is not a
                project result.
              </>
            }
          >
            <LazyFigure ratio={1100 / 560} label="Figure 5">
              <BoostingAnimation />
            </LazyFigure>
          </Figure>
          <Figure
            n={6}
            sub={{ n: '5.2', title: 'Expected shape of the signal' }}
            lead={
              <p>
                Imbalance at the top of the book is the feature we expect to matter most, and its effect should depend on
                the spread: with one tick between bid and ask, a thin side is close to being cleared. Figure 6 sketches
                that expected relationship. It is a stated hypothesis, drawn before the model is trained, and will be
                replaced by the trained model's own surface.
              </p>
            }
            howTo={
              <>
                Height and colour are the predicted move (blue up, vermilion down) for each imbalance and spread. Hover
                to read a point, drag to turn, and use the slider to fix the cross-section shown in the inset.
              </>
            }
            takeaway={<>The hypothesis to test: imbalance should predict most when the spread is one tick. This is illustrative until M7.</>}
            caption={
              <>
                Illustrative partial-dependence surface showing the shape we expect: predicted next-second mid move
                against order-book imbalance (OBI<sub>1</sub>) and spread. It is a hypothesis, not model output. The real
                surface comes from the trained LightGBM model at milestone M7.
              </>
            }
          >
            <LazyFigure ratio={1100 / 620} label="Figure 6">
              <ImbalanceSurface3D />
            </LazyFigure>
          </Figure>
        </section>

        {/* §6 */}
        <section id="s6" className="ruled" aria-labelledby="s6-h">
          <div className="wrap row sec-head">
            <article className="col-main">
              <div className="kicker-mono">§6</div>
              <h2 id="s6-h">Evaluation</h2>
              <LeadIn>
                To test fairly, we relive time in order. The strategy is built and tuned only on earlier days, then
                trades the next day exactly once, with no do-overs. Then we ask how sure we can be, by reshuffling the
                results thousands of times and seeing how much the answer moves.
              </LeadIn>
              <p>
                The evaluation is <Term k="walkforward">walk-forward</Term> over days, and every reported number is{' '}
                <Term k="oos">out-of-sample</Term>. For test day d<sub>i</sub>, the model trains on days d
                <sub>1</sub> to d<sub>i−2</sub>, hyperparameters and α are tuned on d<sub>i−1</sub>, and d<sub>i</sub>{' '}
                is traded exactly once with the settings frozen. The Avellaneda–Stoikov baseline gets the same tuning
                budget on the same validation day, so any difference comes from the forecast and not from extra search.
              </p>
              <p className="m0">
                Performance is the <Term k="sharpe">Sharpe ratio</Term> of one-minute net PnL, after fees and the exit
                cost of any end-of-day position, annualised by √525,600. How its uncertainty is measured is set out in
                §6.2.
              </p>
              <ForPractitioners title="Pre-registration, the tuning objective and the statistics (SPEC §7.1, §8)">
                <ul>
                  <li>
                    <b>Dev days and pre-registration (A1-B4, A1-B5).</b> Days d1–d4 of each symbol are never tested; all
                    development (fill debugging, features, h, grids, order size, latency) happens there. Before the first
                    test run, <code>configs/prereg.json</code> is frozen and its hash written into every run directory.
                    Every test-day simulation, re-runs included, is appended to a test ledger whose count is published.
                  </li>
                  <li>
                    <b>One primary comparison.</b> h = 1 s, full features, LightGBM, no spread skew, base fees, 5 ms
                    latency. Every ablation is secondary: Holm-adjusted, or reported without significance language.
                  </li>
                  <li>
                    <b>Fill-floor objective (A1-B6).</b> Validation selects on mean net PnL per minute subject to a
                    minimum fill count, not on Sharpe, because a strategy with negative edge can raise its Sharpe by
                    trading less. Two controls are always reported: a flat arm and a fill-matched AS arm widened until
                    its fill count equals the ML arm's. PnL is decomposed into spread capture, adverse selection, fees,
                    inventory PnL and exit cost.
                  </li>
                  <li>
                    <b>Studentized paired bootstrap.</b> The primary ΔSharpe interval is a studentized block bootstrap
                    (Ledoit &amp; Wolf 2008) on the paired minute series, block length by Politis–White on ΔPnL and then
                    frozen. Percentile and BCa intervals for each arm; the jackknife uses blocks or days, never single
                    minutes.
                  </li>
                  <li>
                    <b>Day-level checks are mandatory:</b> a Wilcoxon signed-rank test and a day-cluster bootstrap on
                    daily ΔPnL. Test days are d5–d12, 8 per symbol; BTC and ETH on the same date are not independent,
                    so the pooled bootstrap resamples calendar days jointly (A1-S8).
                  </li>
                </ul>
              </ForPractitioners>
            </article>
            <Margin>
              <SideNote title="Note 7.">
                Politis, D. &amp; Romano, J. (1994). The stationary bootstrap. <i>JASA</i> 89(428). Politis, D. &amp;
                White, H. (2004). Automatic block-length selection for the dependent bootstrap.{' '}
                <i>Econometric Reviews</i> 23(1).
              </SideNote>
              <SideNote title="What could go wrong." tone="risk">
                Eight test days per symbol (d5–d12) is a small sample. A wide interval is a legitimate outcome, and it will be
                reported as one rather than tuned away.
              </SideNote>
            </Margin>
          </div>
          <Figure
            n={7}
            sub={{ n: '6.1', title: 'Walk-forward protocol' }}
            lead={
              <p>
                Figure 7 lays the protocol out day by day for one symbol: which days train each fold's model, which day
                tunes it, and which day it trades.
              </p>
            }
            howTo={
              <>
                Columns are days, rows are folds. Blue days train the model, the hatched day tunes it, the red day is
                traded once. Hover a fold to preview it, click to select it, and note the dashed box: d1–d4 are
                development days that are never tested.
              </>
            }
            takeaway={<>No fold ever sees its test day, or anything after it, before trading it.</>}
            caption={
              <>
                Walk-forward protocol, run separately for each symbol. Each fold trains on all days up to two before the
                test day, tunes on the day before it (giving the AS baseline the same search), and trades the test day
                exactly once with frozen settings. This is a schematic of data roles and shows no results.
              </>
            }
          >
            <LazyFigure ratio={1100 / 520} label="Figure 7">
              <WalkForward />
            </LazyFigure>
          </Figure>
          <Figure
            n={8}
            sub={{ n: '6.2', title: 'Uncertainty of the Sharpe ratio' }}
            lead={
              <>
                <p>
                  One-minute PnL is autocorrelated, so a naive standard error would be too narrow. We use the stationary
                  block <Term k="bootstrap">bootstrap</Term> of Politis and Romano, with 10,000 resamples and the block
                  length chosen by the Politis–White rule. Blocks never cross a day boundary.
                </p>
                <p>
                  The two strategies trade the same minutes, so they are resampled in pairs, with the same blocks for
                  both. The quantity of interest is the interval on ΔSharpe, and the paired design keeps market-wide noise
                  from widening it. Figure 8 shows the resampling on synthetic data.
                </p>
              </>
            }
            howTo={
              <>
                Top: one minute of profit or loss per bar. Random runs of consecutive minutes are copied into a new,
                reshuffled series below; each copy gives one dot on the right. Change the block length and compare the
                interval width.
              </>
            }
            takeaway={
              <>
                Minutes that resemble their neighbours carry less information than they appear to. Short blocks hide
                that and give intervals that are too narrow.
              </>
            }
            caption={
              <>
                Illustrative: a stationary block bootstrap on 240 synthetic, autocorrelated one-minute PnL values. Blocks
                of random geometric length never cross a day boundary, and 200 resamples build the Sharpe distribution
                and its 95% percentile interval. The real analysis uses 10,000 paired resamples on the actual test days.
              </>
            }
          >
            <LazyFigure ratio={1100 / 560} label="Figure 8">
              <BootstrapAnimation />
            </LazyFigure>
          </Figure>
        </section>

        {/* §7 */}
        <section id="s7" className="band" aria-labelledby="s7-h">
          <div className="wrap row band-sec">
            <article className="col-main">
              <div className="kicker-mono">§7</div>
              <h2 id="s7-h">
                Results <span className="tag-pending-h">PENDING</span>
              </h2>
              <LeadIn>
                This is where the answer goes. It is blank on purpose: numbers appear only after every test day has been
                traded once, and they will be reported whether or not the forecast helps.
              </LeadIn>
              <p>
                No results are reported yet. They arrive at milestone M8, once every test day has been traded once under
                the protocol above. Until then the key-results box at the top of this paper stays empty, by design.
              </p>
              <p className="m0">Planned figures, each with its interval:</p>
            </article>
            <ol className="planned">
              {PLANNED.map((p) => (
                <li key={p.n}>
                  <span className="planned-n">{p.n}</span>
                  <span>{p.t}</span>
                </li>
              ))}
            </ol>
          </div>
        </section>

        {/* §8 */}
        <section id="s8" aria-labelledby="s8-h">
          <div className="wrap row band-sec">
            <article className="col-main">
              <div className="kicker-mono">§8</div>
              <h2 id="s8-h">Try it</h2>
              <p>
                The same C++ engine, compiled to WebAssembly, will run in this page. You will be able to pick a slice of
                a real day, set the model parameters, and watch the two strategies quote, queue and fill side by side,
                with inventory and PnL updating as the replay runs.
              </p>
              <p className="m0">
                It is not a separate toy model. The demo counts as done only when it reproduces the native simulator's
                results on the same slice.
              </p>
            </article>
            <Margin>
              <SideNote title="Status.">
                Planned. The engine runs natively; the WebAssembly build and its parity check come after the results.
              </SideNote>
            </Margin>
          </div>
        </section>

        <section id="notebook" className="ruled" aria-labelledby="nb-h">
          <div className="wrap notebook">
            <h2 id="nb-h" className="h2-plain">
              Lab notebook
            </h2>
            <p className="nb-intro">Dated entries from the build, including the dead ends.</p>
            <ol className="nb-list">
              {LOG.map((e) => (
                <NotebookEntry key={e.t} date={e.d} title={e.t}>
                  {e.b}
                </NotebookEntry>
              ))}
            </ol>
          </div>
        </section>
      </main>

      <footer className="site-footer">
        <div className="wrap">
          Dataset figures read <span className="mono-inline">data/dataset.json</span> (schema v{DATASET_SCHEMA_VERSION}
          {data ? `, ${data.totals.symbol_days} symbol-days, ${data.totals.n_events.toLocaleString('en-US')} events` : ''}
          ), generated from the converter's statistics files. Figures marked illustrative use synthetic data computed in
          the browser. No strategy results are shown until a logged run exists. <a href={REPO}>Source code</a>.
        </div>
      </footer>
    </div>
  )
}
