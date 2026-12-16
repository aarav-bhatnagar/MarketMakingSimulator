import type { ReactNode } from 'react'
import { ForPractitioners, Stats, Table } from '../components/Prose'
import { DetailPage } from '../components/Shell'
import { EVIDENCE as E } from '../data/known'
import { REPO, pageHref } from '../lib/site'

const doc = (anchor: string, label: string) => <a href={`${REPO}/blob/main/docs/PROJECT.md#${anchor}`}>{label}</a>
const file = (path: string, label: string) => <a href={`${REPO}/blob/main/${path}`}>{label}</a>
const CHECKS = doc('8-verification', 'Report §8')

export function Evidence() {
  const audit = (found: ReactNode, why: string, fix: ReactNode): ReactNode[] => [found, why, fix]
  return (
    <DetailPage
      page="evidence"
      headline="Checked against versions that could disagree"
      summary="A backtest is easy to get wrong in one’s own favour. These are the checks against that, each with its source in the repository."
    >
      <Stats
        items={[
          { v: E.events, k: 'real events replayed and checked' },
          { v: '0', k: `differences from an independent order book in ${E.batchEnds} comparisons` },
          { v: '64', k: 'simulations of unseen test days, none repeated' },
        ]}
      />
      <section aria-labelledby="ind-h">
        <div className="dsec">
          <h2 id="ind-h">Two versions, compared bit for bit</h2>
          <p>Five parts were each compared with a separate version, on real, random or synthetic input.</p>
        </div>
        <Table
          stack
          title="Independent checks"
          columns={['Part', 'Compared with', 'Scope', 'Differences', 'Source']}
          rows={[
            ['Order book', 'A plain sorted-map book', `Best ten levels after each of ${E.batchEnds} update batches, all 24 symbol-days`, '0', CHECKS],
            ['File conversion', 'A separate script reading the raw files', `One symbol-day: ${E.rowCheck} rows, every field`, '0', CHECKS],
            ['Matching engine', 'A plain list-based engine', '100 million random operations', '0', CHECKS],
            ['Model inputs', 'An independent Python version', 'One real hour, all 25 inputs', '0', CHECKS],
            ['Browser simulator', 'The native program', 'Every reported number and every fill, in four configurations', '0', file('site/scripts/test-sim.mjs', 'test-sim.mjs')],
          ]}
        />
        <p className="after">
          {E.cppTests} C++ tests, also run under AddressSanitizer, which detects memory errors, and {E.pyTests} Python tests ({doc('8-verification', 'report §8')}).
        </p>
      </section>
      <section aria-labelledby="fut-h">
        <div className="dsec">
          <h2 id="fut-h">Guards against seeing the future</h2>
          <p>The two usual ways to fool oneself are using data from later and looking at the test before the end. Each has a control in code.</p>
        </div>
        <Table
          stack
          title="Controls"
          columns={['Risk', 'Control', 'Source']}
          rows={[
            ['A model input uses later data', 'Later events are deleted, scrambled or altered at random times. No earlier input may change by a single bit.', file('cpp/tests/test_features.cpp', 'test_features.cpp')],
            ['Our orders react faster than they could', 'A decision uses only what had been received. Its order meets only what happens at the exchange after the delay.', file('SPEC.md', 'SPEC §5')],
            ['A test day is used for tuning', 'The program refuses any recorded day outside the four development days without a frozen registration file, and logs each run before it starts.', file('cpp/tests/test_day_guard.cpp', 'test_day_guard.cpp')],
            ['The best of many tries is reported', 'One primary comparison, named in advance. All development trials are collected by a script that stops if one has no stated purpose.', file('python/mmml/dev_trials.py', 'dev_trials.py')],
          ]}
        />
        <p className="after">
          The registration file is not frozen yet, and no test day has been run. <a href={pageHref('evaluation')}>The test procedure</a>
        </p>
      </section>
      <section aria-labelledby="aud-h">
        <div className="dsec">
          <h2 id="aud-h">What the audits found</h2>
          <p>
            A separate reviewer, an AI agent with read-only access, searches for errors that would flatter a result. The first two rows were found in
            the design, before any execution code existed.
          </p>
        </div>
        <Table
          stack
          title="Findings"
          columns={['Found', 'Why it mattered', 'Fixed by']}
          rows={[
            audit('Orders met the market on the time of receipt', 'Hides the 3 to 14 ms feed delay in which an outdated quote is hit', 'Two clocks: decide on receipt time, match on exchange time'),
            audit('A trade was replayed on a book that already included it', 'Counts volume twice and produces too many fills', 'Trades and book updates reconciled on exchange time'),
            audit('A slow new order held back the cancel on the other side', 'Leaves outdated quotes in the market', 'Cancels are always sent first'),
            audit('A test day could be simulated freely', 'The final test is no longer unseen', 'Refusal, registration file and log, enforced by the program'),
            audit('A training run could print its score on a test day', 'Settings could be chosen knowing the answer', 'Scores are withheld until the day’s test runs are finished'),
          ]}
        />
        <p className="after">Summary of the audits: {doc('8-verification', 'report §8')}.</p>
      </section>
      <section aria-labelledby="spd-h">
        <div className="dsec">
          <h2 id="spd-h">
            Fast enough to repeat everything
          </h2>
          <p>The order book handles 135 million events per second over all 2.66 billion. A full day of BTC trading runs in 12 seconds, so hundreds of full-day runs are practical.</p>
        </div>
        <Table
          stack
          title="Speed"
          columns={['Part', 'Before', 'Now', 'What made the difference']}
          rows={[
            ['Full backtest, one BTC day, 83 million events', '49.3 seconds, 2,715\u00a0MiB', '12.2 seconds, 141\u00a0MiB', 'File read in pieces; a direct price index instead of a hash table; price levels packed into one cache line'],
            ['Matching engine, real BTC order flow', '2.9 million operations/s', '19.6 million operations/s', 'Flat price ladder, pooled orders, and an order index that keeps neighbours together in memory'],
            ['Order book alone, two days', '10.4 million events/s', '145.5 million events/s', 'Arrays indexed by price, with a bitmap to find the best one'],
          ]}
        />
        <ForPractitioners title="Conditions of these measurements">
          <ul>
            <li>AMD Ryzen AI 9 HX 370, MSVC 14.52, /O2. Nothing else was running.</li>
            <li>
              Full backtest: BTC 2024-12-01, median of 6 runs (4 for the version before), wall time of the day loop including the file read; commit <code>704e070</code> is the version before. The
              outputs of both versions are byte-identical.
            </li>
            <li>
              Matching engine: median of 5, on the order flow rebuilt from the first 30 million events of BTC 2025-11-01, against a <code>std::map</code> and{' '}
              <code>std::list</code> engine.
            </li>
            <li>
              Order book: file reading excluded, two symbol-days, against a <code>std::map</code> book. Over all 24 symbol-days it runs at 135.2 million events/s, or 99.6 million when prices are read after every batch.
            </li>
            <li>Source: {doc('9-performance', 'report §9')}.</li>
          </ul>
        </ForPractitioners>
      </section>
    </DetailPage>
  )
}
