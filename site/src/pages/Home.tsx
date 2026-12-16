import { lazy, type ReactNode } from 'react'
import { Figure, LazyFigure } from '../components/Figure'
import { Term } from '../components/Glossary'
import { Stats } from '../components/Prose'
import { Shell } from '../components/Shell'
import { KNOWN, VOLATILITY } from '../data/known'
import Surface3D from '../figures/Surface3D'
import { useDataset } from '../lib/dataset'
import { pageHref, REPO, type PageKey } from '../lib/site'
import { TryIt } from './TryIt'

// The overview: the order-book surface, the simulator, then one figure per topic, each
// linking to its detail page. Figure 1 is bundled; the others load as they are approached.

const Stack3D = lazy(() => import('../figures/Stack3D'))
const DataCity3D = lazy(() => import('../figures/DataCity3D'))
const QueueTowers3D = lazy(() => import('../figures/QueueTowers3D'))
const QuoteExplorer = lazy(() => import('../figures/QuoteExplorer'))
const WalkForward = lazy(() => import('../figures/WalkForward'))

/** One topic. `old` lists the section anchors of the former single page that now lead here. */
function Topic({ id, n, page, link, title, text, old = [], children }: {
  id: string
  n: string
  page: PageKey
  link: string
  title: string
  text: ReactNode
  old?: string[]
  children: ReactNode
}) {
  return (
    <section id={id} className="wrap sec topic" aria-labelledby={`${id}-h`}>
      {old.map((o) => (
        <span key={o} id={o} className="anchor" />
      ))}
      <div className="topic-head">
        <span className="sec-n" aria-hidden="true">
          {n}
        </span>
        <h2 id={`${id}-h`}>{title}</h2>
        <div className="topic-text">
          <p>{text}</p>
          <a className="more" href={pageHref(page)}>
            {link}
          </a>
        </div>
      </div>
      {children}
    </section>
  )
}

export function Home() {
  const ds = useDataset()
  const data = ds === 'error' ? null : ds
  return (
    <Shell page="home">
      <section id="abstract" className="hero" aria-labelledby="title">
        <span id="s1" className="anchor" />
        <Surface3D />
        <div className="wrap hero-text">
          <h1 id="title">
            Can machine learning make markets?
            <span>LightGBM forecasts, tested in a C++ exchange simulator</span>
          </h1>
          <div className="hero-ask">
            <p>
              A market maker offers to buy and to sell at the same time. Does a forecast from the <Term k="book">order book</Term> improve its
              prices, once fees, delays and queues are counted?
            </p>
            <div className="byline">Aarav Bhatnagar · Working paper, December 2026</div>
          </div>
        </div>
      </section>

      <TryIt />

      <section id="system" className="wrap sec" aria-labelledby="system-h">
        <span id="contents" className="anchor" />
        <div className="system">
          <div>
            <h2 id="system-h">A real exchange, replayed event by event</h2>
            <Stats
              items={[
                { v: data ? `${(data.totals.n_events / 1e9).toFixed(2)} bn` : '…', k: 'real order-book changes and trades' },
                { v: data ? data.totals.symbol_days : '…', k: 'days: BTC and ETH on twelve dates' },
                { v: KNOWN.l2Validation.mismatches, k: `differences from an independent book, checked ${KNOWN.l2Validation.batchEnds} times` },
              ]}
            />
            <a className="more" href={pageHref('evidence')}>
              What was checked, and what the audits found
            </a>
          </div>
          <Figure n={3} caption="Each layer feeds the one below it. Select a layer for its method.">
            <LazyFigure ratio={1.5} label="Figure 3">
              <Stack3D />
            </LazyFigure>
          </Figure>
        </div>
      </section>

      <Topic
        id="data"
        n="1"
        page="data"
        link="How the data is handled"
        old={['s2']}
        title="Billions of events, but only twelve dates"
        text="Every order-book change and trade on the first of each month: ample for testing an engine, few days for judging a strategy."
      >
        <Figure n={4} caption="One block is one day of one symbol. The busiest day has three times the events of the quietest.">
          {ds === 'error' ? (
            <div className="fig-placeholder" style={{ aspectRatio: 2.2 }} role="alert">
              <span>Could not load data/dataset.json.</span>
            </div>
          ) : data ? (
            <LazyFigure ratio={2.2} label="Figure 4">
              <DataCity3D dataset={data} />
            </LazyFigure>
          ) : (
            <div className="fig-placeholder" style={{ aspectRatio: 2.2 }} role="img" aria-label="Figure 4 (loading)" />
          )}
        </Figure>
      </Topic>

      <Topic
        id="engine"
        n="2"
        page="engine"
        link="How a fill is decided"
        old={['s3']}
        title="A quote has to wait its turn"
        text="Counting a trade as soon as the price touches our order overstates profit. Here it joins the back of the queue and fills only after the orders ahead have traded or been cancelled."
      >
        <Figure n={5} illustrative caption="Send a trade or a cancel and watch the volume ahead of our order, outlined. The front of each queue is at the bottom.">
          <LazyFigure ratio={1.9} label="Figure 5">
            <QueueTowers3D />
          </LazyFigure>
        </Figure>
      </Topic>

      <Topic
        id="strategy"
        n="3"
        page="strategy"
        link="The decision and the signal"
        old={['s4', 's5']}
        title="A forecast moves both quotes"
        text={
          <>
            The classic rule shifts its quotes to shed <Term k="inventory">inventory</Term> but has no view on where
            the price is going; a forecast adds one.
          </>
        }
      >
        <Figure n={6} illustrative caption="Raise the forecast: both quotes move with it, while the distance between them keeps its formula.">
          <LazyFigure ratio={1.9} label="Figure 6">
            <QuoteExplorer />
          </LazyFigure>
        </Figure>
      </Topic>

      <Topic
        id="evaluation"
        n="4"
        page="evaluation"
        link="How it was judged, and the outcome"
        old={['s6']}
        title="Each test day is traded once"
        text="The model trains on earlier days, tunes on one, then trades the next with settings frozen. Whatever it is compared with gets the same tuning."
      >
        <Figure n={7} caption="The protocol for one symbol: twelve dates, eight rounds. Each test day was run once.">
          <LazyFigure ratio={2.1} label="Figure 7">
            <WalkForward />
          </LazyFigure>
        </Figure>
      </Topic>

      <section id="results" className="band" aria-labelledby="results-h">
        <span id="s7" className="anchor" />
        <span id="notebook" className="anchor" />
        <div className="wrap sec result-vol">
          <div>
            <h2 id="results-h">LightGBM forecasts volatility better than the standard model</h2>
            <p>
              How far the price will move in the next hour is easier to predict than which way, and it sets how wide a market maker should quote.
              Tested once on 2024 to 2026, data kept aside until the rules were fixed.
            </p>
            <a className="more" href={pageHref('evaluation', '#volatility')}>
              The test and its limits
            </a>
          </div>
          <Stats
            items={[
              { v: VOLATILITY.btc.gain, k: `lower error for BTC (95% interval ${VOLATILITY.btc.interval})` },
              { v: VOLATILITY.eth.gain, k: `lower error for ETH (95% interval ${VOLATILITY.eth.interval})` },
            ]}
          />
          <p className="result-note">
            This is a better forecast, not a trading profit. The forecast of the next second’s price was also accurate, but it did not make the market
            maker more profitable on unseen days: the moves it predicts are smaller than the fee. The{' '}
            <a href={`${REPO}/blob/main/docs/PROJECT.md#7-findings`}>design report</a> gives every result, including the strategies that failed.
          </p>
        </div>
      </section>
    </Shell>
  )
}
