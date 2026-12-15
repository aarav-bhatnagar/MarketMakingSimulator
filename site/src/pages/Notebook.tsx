import { DetailPage } from '../components/Shell'
import { KNOWN } from '../data/known'

const LOG = [
  { d: '2026-12-15', t: 'The simulator runs in the browser', b: 'The WebAssembly build matches the native one bit for bit. The demonstration uses a synthetic market, because the data licence does not permit redistribution.' },
  { d: '2026-12-14', t: 'Order book validated', b: `${KNOWN.l2Validation.mismatches} mismatches with a reference book at ${KNOWN.l2Validation.batchEnds} batch ends over ${KNOWN.l2Validation.days} symbol-days.` },
  { d: '2026-12-14', t: 'All 24 symbol-days converted', b: 'Feed reconnects were found on several days, with up to 7 snapshot blocks. The book is rebuilt at each.' },
  { d: '2026-12-14', t: 'Data source: Tardis free samples', b: 'Full-resolution order books at no cost. The price is one day per month.' },
  { d: '2026-12-14', t: 'GPU training ruled out, for now', b: 'The LightGBM 4.7 Windows wheel has no GPU learner. On CPU, 2M rows × 30 features × 200 rounds train in 8.8 s.' },
  { d: '2026-12-14', t: 'Queues as real FIFOs', b: 'A statistical queue counter was replaced by a matching engine in which our quotes wait behind reconstructed orders.' },
  { d: '2026-12-14', t: 'One feature implementation', b: 'Features exist only in C++, so training and backtest cannot disagree.' },
]

export function Notebook() {
  return (
    <DetailPage page="notebook" headline="Decisions and dead ends, dated" summary="Entries from the build, newest first.">
      <ol className="nb-list">
        {LOG.map((e) => (
          <li key={e.t}>
            <time dateTime={e.d}>{e.d}</time>
            <b>{e.t}</b>
            <span>{e.b}</span>
          </li>
        ))}
      </ol>
    </DetailPage>
  )
}
