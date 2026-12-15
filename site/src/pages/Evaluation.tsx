import { lazy } from 'react'
import { Figure, LazyFigure } from '../components/Figure'
import { Term } from '../components/Glossary'
import { DevResults, Finding } from '../components/DevResults'
import { FinalResults } from '../components/FinalResults'
import { ForPractitioners, Stats, Table } from '../components/Prose'
import { DetailPage } from '../components/Shell'
import { useResults } from '../lib/results'
import { pageHref } from '../lib/site'

const BootstrapAnimation = lazy(() => import('../figures/BootstrapAnimation'))

export function Evaluation() {
  const res = useResults()
  const data = res === 'error' ? null : res
  const study = data?.studies.find((s) => s.id === 'as1')
  const tested = data?.comparisons.some((c) => c.stage === 'test') ?? false
  return (
    <DetailPage
      page="evaluation"
      headline="The test is fixed before the answer is known"
      summary={
        <>
          Testing is <Term k="walkforward">walk-forward</Term>, as in <a href={pageHref('home', '#fig-7')}>Figure 7 of the overview</a>. Days,
          grids and the primary comparison are frozen before the first test run.
        </>
      }
    >
      <Stats
        items={[
          { v: '8', k: 'test days per symbol' },
          { v: '1', k: 'primary comparison' },
          { v: '10,000', k: 'paired bootstrap resamples, planned' },
        ]}
      />
      <section id="development" aria-labelledby="dev-h" aria-busy={res === null}>
        <div className="dsec">
          <h2 id="dev-h">
            No setting that trades enough was profitable <span className="tag">Development data</span>
          </h2>
          {study && <Finding study={study} />}
        </div>
        {study ? (
          <DevResults study={study} />
        ) : (
          <div className="fig-placeholder dev-wait" role={res ? 'alert' : undefined}>
            <span>{res ? 'Could not load data/results.json.' : 'Loading results…'}</span>
          </div>
        )}
      </section>
      {data && [...data.comparisons, ...data.ablations].some((c) => c.stage === 'development') && (
        <section aria-labelledby="dml-h">
          <h2 id="dml-h">
            With and without the forecast <span className="tag">Development data</span>
          </h2>
          <FinalResults results={data} stage="development" />
        </section>
      )}
      <section id="results" aria-labelledby="res-h">
        <div className="dsec">
          <h2 id="res-h">Test result {!tested && <span className="tag">Pending</span>}</h2>
          <p>
            {tested
              ? 'Every test day was evaluated once, with frozen settings.'
              : 'No test-day result exists yet. Each entry will appear with its interval and run ID.'}
          </p>
        </div>
        <FinalResults results={data} stage="test" />
      </section>
      <section aria-labelledby="bs-h">
        <div className="dsec">
          <h2 id="bs-h">Neighbouring minutes are not independent</h2>
          <p>
            Treating autocorrelated minutes of profit as independent gives intervals that are too narrow. The{' '}
            <Term k="bootstrap">block bootstrap</Term> resamples runs of consecutive minutes instead.
          </p>
        </div>
        <Figure n="4.3" illustrative caption="A stationary block bootstrap on 240 synthetic minutes. Change the block length and compare the interval width.">
          <LazyFigure ratio={2} label="Figure 4.3">
            <BootstrapAnimation />
          </LazyFigure>
        </Figure>
      </section>
      <section aria-labelledby="pre-h">
        <div className="dsec">
          <h2 id="pre-h">What is fixed in advance</h2>
          <p>Eight days is a small sample. A wide interval is a legitimate outcome and will be reported as one.</p>
        </div>
        <Table
          title="Protocol"
          columns={['Item', 'Commitment']}
          rows={[
            ['Development days', 'The first four days of each symbol. They are never tested.'],
            ['Pre-registration', 'Days, grids and the primary configuration are frozen and hashed into every run.'],
            ['Test ledger', 'Every simulation of a test day is logged, reruns included, and the count is published.'],
            ['Baseline', 'Plain Avellaneda–Stoikov gets the same search over its own parameters on the same day.'],
          ]}
        />
        <ForPractitioners title="Objective and statistics (SPEC §7.1, §8)">
          <ul>
            <li>
              Sharpe is the mean over the standard deviation of one-minute net PnL, annualised by √525,600. The exit cost falls inside
              the last minute of the day (A1-S9).
            </li>
            <li>
              <b>Primary comparison:</b> h = 1 s, full features, LightGBM, no spread skew, base fees, 5 ms latency. Every ablation is
              secondary: Holm-adjusted, or reported without significance language.
            </li>
            <li>
              <b>Selection</b> is on mean net PnL per minute subject to a minimum fill count, not on Sharpe, because a strategy with
              negative edge can raise its Sharpe by trading less (A1-B6).
            </li>
            <li>
              <b>Controls:</b> a flat arm, and a fill-matched AS arm widened until its fill count equals that of the learned arm.
            </li>
            <li>
              <b>Primary interval:</b> a studentised block bootstrap (Ledoit and Wolf, 2008) on the paired minute series, with
              Politis–White block length chosen on the PnL difference and then frozen. Blocks never cross a day.
            </li>
            <li>
              <b>Day-level checks:</b> a Wilcoxon signed-rank test and a day-cluster bootstrap. BTC and ETH on one date are dependent,
              so pooled resampling draws calendar days jointly (A1-S8).
            </li>
          </ul>
        </ForPractitioners>
        <p className="refs">
          Politis and Romano (1994), JASA 89(428). Politis and White (2004), Econometric Reviews 23(1). Ledoit and Wolf (2008).
        </p>
      </section>
    </DetailPage>
  )
}
