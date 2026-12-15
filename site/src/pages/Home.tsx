import { lazy, type ReactNode } from 'react'
import { Figure, LazyFigure } from '../components/Figure'
import { Term } from '../components/Glossary'
import { Pending, Stats } from '../components/Prose'
import { Shell } from '../components/Shell'
import { KNOWN } from '../data/known'
import Surface3D from '../figures/Surface3D'
import { useDataset } from '../lib/dataset'
import { pageHref, type PageKey } from '../lib/site'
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
            Learning to quote
            <span>Order-book signals for Avellaneda–Stoikov market making</span>
          </h1>
          <div className="hero-ask">
            <p>
              Does a one-second price forecast raise a market maker’s profit after <Term k="latency" />,{' '}
              <Term k="queue">queue position</Term> and fees?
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
            <h2 id="system-h">One event loop, four layers</h2>
            <Stats
              items={[
                { v: data ? `${(data.totals.n_events / 1e9).toFixed(2)} bn` : '…', k: 'order-book and trade events' },
                { v: data ? data.totals.symbol_days : '…', k: 'symbol-days of BTC and ETH' },
                { v: KNOWN.l2Validation.mismatches, k: `book mismatches in ${KNOWN.l2Validation.batchEnds} checks` },
              ]}
            />
          </div>
          <Figure n={3} caption="The system, exploded. Select a layer for its method.">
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
        link="Data and order book"
        old={['s2']}
        title="Billions of events, but only twelve dates"
        text="Every order-book change and trade on the first of each month: ample for testing an engine, a small sample for statistics."
      >
        <Figure n={4} caption="Events per symbol-day, from the converter’s statistics.">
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
        link="Matching engine and execution"
        old={['s3']}
        title="A quote has to wait its turn"
        text="Filling a quote on touch overstates profit. Here it joins the back of the queue and fills only after the volume ahead has traded or cancelled."
      >
        <Figure n={5} illustrative caption="Price-time priority. The outlined order is ours; the front of each queue is at the bottom.">
          <LazyFigure ratio={1.9} label="Figure 5">
            <QueueTowers3D />
          </LazyFigure>
        </Figure>
      </Topic>

      <Topic
        id="strategy"
        n="3"
        page="strategy"
        link="Strategy and signal"
        old={['s4', 's5']}
        title="One extra term moves the quote out of the way"
        text={
          <>
            Avellaneda–Stoikov leans against <Term k="inventory">inventory</Term> but has no view on direction. The forecast adds
            αŝs; at α = 0 the original model returns exactly.
          </>
        }
      >
        <Figure n={6} illustrative caption="The quoting rule on one price ladder. The forecast shifts the centre of the quotes, not the spread formula.">
          <LazyFigure ratio={1.9} label="Figure 6">
            <QuoteExplorer />
          </LazyFigure>
        </Figure>
      </Topic>

      <Topic
        id="evaluation"
        n="4"
        page="evaluation"
        link="Evaluation and results"
        old={['s6']}
        title="Each test day is traded once"
        text="The model trains on earlier days, tunes on one, then trades the next with settings frozen. The baseline has the same tuning budget."
      >
        <Figure n={7} caption="The planned walk-forward protocol for one symbol. No test-day result exists yet.">
          <LazyFigure ratio={2.1} label="Figure 7">
            <WalkForward />
          </LazyFigure>
        </Figure>
      </Topic>

      <section id="results" className="band" aria-labelledby="results-h">
        <span id="s7" className="anchor" />
        <span id="notebook" className="anchor" />
        <div className="wrap sec result">
          <h2 id="results-h">
            Result <span className="tag">Pending</span>
          </h2>
          <div className="result-v">
            <Pending>[X] → [Y]</Pending>
            <span>
              Net <Term k="sharpe">Sharpe ratio</Term> on unseen days, without and with the forecast
            </span>
          </div>
          <div className="result-notes">
            <p>
              If the 95% interval on the difference includes zero, the forecast has not been shown to help. Either outcome will be
              reported.
            </p>
            <p>
              <span className="tag">Development data</span> On four tuning days, no baseline setting with at least 100 fills every day
              was profitable at base fees. <a href={pageHref('evaluation', '#development')}>Explore the runs</a>
            </p>
          </div>
        </div>
      </section>
    </Shell>
  )
}
