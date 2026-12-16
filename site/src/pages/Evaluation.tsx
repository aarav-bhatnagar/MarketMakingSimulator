import { lazy } from 'react'
import { Figure, LazyFigure } from '../components/Figure'
import { Term } from '../components/Glossary'
import { DevResults, Finding } from '../components/DevResults'
import { FinalResults } from '../components/FinalResults'
import { ForPractitioners, Stats, Table } from '../components/Prose'
import { DetailPage } from '../components/Shell'
import { useResults } from '../lib/results'
import { VOLATILITY as V } from '../data/known'
import { pageHref, REPO } from '../lib/site'

const BootstrapAnimation = lazy(() => import('../figures/BootstrapAnimation'))

export function Evaluation() {
  const res = useResults()
  const data = res === 'error' ? null : res
  const study = data?.studies.find((s) => s.id === 'as1')
  const tested = data?.comparisons.some((c) => c.stage === 'test') ?? false
  return (
    <DetailPage
      page="evaluation"
      headline="Fix the test before seeing the answer"
      summary={
        <>
          The test ran the same market maker with and without the forecast, on days neither had seen, and compared profit after all costs with the
          risk taken. This is{' '}
          <Term k="walkforward">walk-forward</Term> testing, drawn in <a href={pageHref('home', '#fig-7')}>Figure 7 of the overview</a>.
        </>
      }
    >
      <Stats
        items={[
          { v: '8', k: 'test days per symbol: few, so intervals are wide' },
          { v: '1', k: 'comparison carried the claim, named in advance' },
          { v: '0', k: 'test simulations repeated' },
        ]}
      />
      {study && (
        <section id="development" aria-labelledby="dev-h">
          <div className="dsec">
            <h2 id="dev-h">
              Settings on the development days <span className="tag">Development data</span>
            </h2>
            <Finding study={study} />
          </div>
          <DevResults study={study} />
        </section>
      )}
      {data && [...data.comparisons, ...data.ablations].some((c) => c.stage === 'development') && (
        <section aria-labelledby="dml-h">
          <h2 id="dml-h">
            With and without the forecast <span className="tag">Development data</span>
          </h2>
          <FinalResults results={data} stage="development" />
        </section>
      )}
      {tested && (
        <section id="results" aria-labelledby="res-h">
          <div className="dsec">
            <h2 id="res-h">Test result</h2>
            <p>Every test day was evaluated once, with frozen settings.</p>
          </div>
          <FinalResults results={data} stage="test" />
        </section>
      )}
      <section id="outcome" aria-labelledby="out-h">
        <div className="dsec">
          <h2 id="out-h">The forecast was right, and it did not pay</h2>
          <p>
            On all eight unseen dates the model still predicted the next second well. It did not make the market maker more profitable: the predicted move
            is smaller than the fee, and quotes are filled just as the price jumps through them. Both versions lost money, and the one with the forecast
            lost more. <a href={`${REPO}/blob/main/docs/PROJECT.md#the-final-test`}>The full result</a>
          </p>
        </div>
      </section>
      <section id="volatility" aria-labelledby="vol-h">
        <div className="dsec">
          <h2 id="vol-h">Volatility: a confirmed improvement</h2>
          <p>
            A market maker also needs to know how far the price may move, whichever way it goes, because that sets how wide to quote. LightGBM was compared
            with HAR, the standard volatility model, on every hour from January 2024 to November 2026. The pass rule was published before that data was
            downloaded, and the test was run once.
          </p>
        </div>
        <Table
          title="LightGBM's error below the standard model"
          columns={["LightGBM's error is lower by", 'BTC', 'ETH']}
          mono
          stack
          rows={[
            ['Below the standard model, whole period', V.btc.gain, V.eth.gain],
            ['95% interval', V.btc.interval, V.eth.interval],
            ...['2024', '2025', '2026, to November'].map((y, i) => [y, V.btc.years[i], V.eth.years[i]]),
            ['Below a linear model with the same inputs', V.btc.same, V.eth.same],
          ]}
        />
        <p className="refs">
          {V.hours} hours per coin, run {V.run}. This is a better forecast, not a trading profit, and it has not been used in the strategy. A second
          study tested on the same period, a trading strategy over days, did not pass.{' '}
          <a href={`${REPO}/blob/main/results/summary/final_volatility.md`}>Method and limits</a>
        </p>
      </section>
      <section aria-labelledby="bs-h">
        <div className="dsec">
          <h2 id="bs-h">Neighbouring minutes are not independent</h2>
          <p>
            Results of neighbouring minutes are often related. Counting them as separate evidence makes a result look more certain than it is, so the{' '}
            <Term k="bootstrap">block bootstrap</Term> resamples whole runs of minutes.
          </p>
        </div>
        <Figure n={study ? '4.3' : '4.1'} illustrative caption={<>Lengthen the blocks and compare the interval of the <Term k="sharpe">Sharpe ratio</Term> with the one that treats minutes as independent.</>}>
          <LazyFigure ratio={2} label={study ? 'Figure 4.3' : 'Figure 4.1'}>
            <BootstrapAnimation />
          </LazyFigure>
        </Figure>
      </section>
      <section aria-labelledby="pre-h">
        <div className="dsec">
          <h2 id="pre-h">What is fixed in advance</h2>
          <p>With eight days, trying many variants and reporting the best would be enough to find something. These rules prevent that. No improvement in profit is claimed.</p>
        </div>
        <Table
          title="Protocol"
          columns={['Item', 'Commitment']}
          rows={[
            ['Development days', 'The first four days of each symbol. They are never tested.'],
            ['Pre-registration', 'Days, settings to try, the measure of success and the one comparison are frozen before the first test run. This was done on 16 December 2026, and each test day was then run once.'],
            ['Test ledger', 'The program refuses a test day without the frozen file, and logs every run, repeats included.'],
            ['Fair comparison', 'The version without the forecast is tuned on the same days with the same number of tries.'],
          ]}
        />
        <ForPractitioners title="The statistics in detail (SPEC §7.1, §8)">
          <ul>
            <li>
              Sharpe is the mean over the standard deviation of one-minute net PnL, annualised by √525,600. The exit cost falls inside
              the last minute of the day (A1-S9).
            </li>
            <li>
              <b>Multiple testing:</b> exactly one primary comparison. Every other one is secondary: Holm-adjusted, or reported without significance
              language.
            </li>
            <li>
              <b>Selection</b> is on mean net PnL per minute subject to a minimum fill count, not on Sharpe, because any strategy
              that pays more than it earns can raise its Sharpe by trading less (A1-B6).
            </li>
            <li>
              <b>Controls:</b> no trading at all, and a version without the signal, widened until it has as many fills as the version with it.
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
