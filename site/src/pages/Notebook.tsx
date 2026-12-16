import { DetailPage } from '../components/Shell'

// Sources: the decision log in docs/PROJECT.md as of commit 13261df (§5 to §10 and §13).
const LOG = [
  { d: '2026-12-15', t: 'A day of BTC in 18 seconds, not 70', b: 'The lookup of price levels used a hash table that filled up as prices moved, so every run slowed down over the day. A direct index removed that. Preliminary timing.' },
  { d: '2026-12-15', t: 'Test days are locked', b: 'A review found that nothing stopped a test day from being simulated by mistake. The program now refuses one without a frozen registration file.' },
  { d: '2026-12-15', t: 'A synthetic market for the browser', b: 'The data licence does not permit publishing recorded order books. The demonstration runs the real engine on a generated market instead.' },
  { d: '2026-12-14', t: 'Queues rebuilt order by order', b: 'A statistical estimate of the queue was dropped for a matching engine in which our orders wait behind reconstructed ones. Fills now follow the same rules as at the exchange.' },
  { d: '2026-12-14', t: 'Inputs computed once, in C++', b: 'With one implementation for training and for trading, a model cannot see different inputs in the two. A Python version exists only as a check.' },
  { d: '2026-12-14', t: 'Training stays on the CPU', b: 'The packaged LightGBM has no GPU support on this system. It was not needed: 2 million rows train in 8.8 s.' },
  { d: '2026-12-14', t: 'Free data, one day a month', b: 'Full-detail order books at no cost, but only for the first of each month. That gives twelve dates and wide intervals.' },
]

export function Notebook() {
  return (
    <DetailPage page="notebook" headline="Decisions, and what forced them" summary="Newest first.">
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
