import { useCallback, useEffect, useId, useRef, useState, type ReactNode } from 'react'

// Glossary terms with a hover / tap / focus popover. Each entry has a plain
// sentence for newcomers and, where useful, a precise one for practitioners.

const GLOSSARY = {
  book: {
    term: 'Order book',
    plain: 'The list of all offers waiting to buy (bids) and to sell (asks), grouped by price.',
    pro: 'Here the L2 book: total size per price, rebuilt from Binance depth updates and snapshots.',
  },
  bidask: {
    term: 'Bid and ask',
    plain: 'The bid is the highest price a waiting buyer offers; the ask is the lowest price a waiting seller accepts.',
  },
  spread: {
    term: 'Spread',
    plain: 'The gap between the lowest ask and the highest bid. Whoever trades at once pays half of it; whoever waits can earn it.',
    pro: 'Measured in ticks. BTCUSDT and ETHUSDT usually trade at a one-tick spread.',
  },
  mid: {
    term: 'Mid-price',
    plain: 'Halfway between the best bid and the best ask, used as the reference price of the moment.',
  },
  tick: {
    term: 'Tick',
    plain: 'The smallest price step the exchange allows (0.1 USDT for BTCUSDT, 0.01 for ETHUSDT).',
    pro: 'Prices are integer ticks inside the engine; no floating-point price ever reaches the book or the matching logic.',
  },
  queue: {
    term: 'Queue priority',
    plain: 'At one price, orders are filled first come, first served. Joining late means waiting behind everyone already there.',
    pro: 'Price-time (FIFO) priority. Exchange liquidity is rebuilt as individual orders from aggregate data, so queue position is modelled, not observed.',
  },
  inventory: {
    term: 'Inventory',
    plain: 'What we hold: bought minus sold, negative if we sold more. Its value changes with the price.',
    pro: 'Controlled by the shift of the reservation price, a hard limit |q| ≤ q_max and the cost of closing at the end.',
  },
  spreadEarned: {
    term: 'Spread earned',
    plain: 'How much better than the mid-price our fills were, at the moment of each fill.',
    pro: 'Sum over our fills of size × distance to the mid just before the filling event.',
  },
  inventoryResult: {
    term: 'Inventory result',
    plain: 'What the position gained or lost as the price moved after the fills. It is often negative: the price tends to move against a fresh fill.',
    pro: 'Sum of position × change of the mid, accumulated on its own and checked against the cash account. The second statement holds in every run of the test on this market that has at least 30 fills.',
  },
  closing: {
    term: 'Closing cost',
    plain: 'At the end, the remaining position is sold or bought back at once, paying the spread and the higher taker fee.',
  },
  cross: {
    term: 'Paying the spread',
    plain: 'Accepting the best waiting offer. The trade is done at once, at a price half a spread worse than the mid-price.',
    pro: 'Also called crossing the spread: a marketable order, which pays the taker fee.',
  },
  rest: {
    term: 'Waiting (resting an order)',
    plain: 'Placing an offer in the book until someone accepts it. The price is better, but the trade may never happen.',
    pro: 'A passive limit order, which pays the maker fee and takes its place in the queue.',
  },
  sharpe: {
    term: 'Sharpe ratio',
    plain: 'Average profit divided by how much it varies. Higher means steadier, not only larger.',
    pro: 'mean / sd of 1-minute net PnL, annualised by √525,600, over all test days concatenated.',
  },
  walkforward: {
    term: 'Walk-forward',
    plain: 'Learn from past days, test on the next one, then move one day forward and repeat.',
    pro: 'Expanding training window d1…d(i−2), tuning on d(i−1), test d(i) traded once with frozen parameters.',
  },
  bootstrap: {
    term: 'Bootstrap',
    plain: 'Estimating how uncertain a number is by recomputing it on many random re-draws of the data.',
    pro: 'Stationary block bootstrap (Politis–Romano): random-length blocks keep the autocorrelation of minute PnL.',
  },
  gbm: {
    term: 'LightGBM / gradient boosting',
    plain: 'A forecaster made of many small decision trees, each one correcting the errors left by those before it.',
    pro: 'LightGBM 4.7, L2 objective, seeded and deterministic; tree count by early stopping on the validation day.',
  },
  obi: {
    term: 'Order-book imbalance',
    plain: 'The balance between size waiting to buy and size waiting to sell: +1 is all buyers, −1 all sellers.',
    pro: 'OBI_n = (Σbid_n − Σask_n)/(Σbid_n + Σask_n) over the best n prices, in lots.',
  },
  maker: {
    term: 'Maker / taker',
    plain: 'A maker posts an order and waits; a taker accepts a waiting order immediately. Exchanges charge takers more.',
    pro: 'Binance USDT-M base tier: maker 2.0 bp, taker 5.0 bp. Our quotes are post-only, so they never take.',
  },
  bp: {
    term: 'Basis point (bp)',
    plain: 'One hundredth of a percent: 0.01%.',
  },
} as const

export type TermKey = keyof typeof GLOSSARY

/** Inline jargon with a popover definition (hover, focus or tap). */
export function Term({ k, children }: { k: TermKey; children?: ReactNode }) {
  const g = GLOSSARY[k] as { term: string; plain: string; pro?: string }
  const id = useId()
  const [open, setOpen] = useState(false)
  const [pos, setPos] = useState<{ left: number; top: number; up: boolean }>({ left: 0, top: 0, up: false })
  const btn = useRef<HTMLButtonElement>(null)
  const pinned = useRef(false)

  const place = useCallback(() => {
    const b = btn.current
    if (!b) return
    const r = b.getBoundingClientRect()
    const vw = document.documentElement.clientWidth
    const w = Math.min(320, vw - 24)
    const left = Math.max(12, Math.min(vw - w - 12, r.left + r.width / 2 - w / 2))
    const up = r.bottom + 170 > window.innerHeight && r.top > 190
    setPos({ left, top: up ? r.top - 8 : r.bottom + 8, up })
  }, [])

  const show = useCallback(() => {
    place()
    setOpen(true)
  }, [place])
  const hide = useCallback(() => {
    pinned.current = false
    setOpen(false)
  }, [])

  useEffect(() => {
    if (!open) return
    const onKey = (e: KeyboardEvent) => e.key === 'Escape' && hide()
    const onDown = (e: PointerEvent) => {
      if (btn.current && !btn.current.parentElement?.contains(e.target as Node)) hide()
    }
    window.addEventListener('keydown', onKey)
    window.addEventListener('pointerdown', onDown)
    window.addEventListener('scroll', hide, { passive: true })
    window.addEventListener('resize', hide)
    return () => {
      window.removeEventListener('keydown', onKey)
      window.removeEventListener('pointerdown', onDown)
      window.removeEventListener('scroll', hide)
      window.removeEventListener('resize', hide)
    }
  }, [open, hide])

  return (
    <span className="term-wrap">
      <button
        ref={btn}
        type="button"
        className="term"
        aria-expanded={open}
        aria-describedby={open ? id : undefined}
        onMouseEnter={show}
        onMouseLeave={() => !pinned.current && setOpen(false)}
        onFocus={show}
        onBlur={() => !pinned.current && setOpen(false)}
        onClick={() => {
          pinned.current = !pinned.current || !open
          if (pinned.current) show()
          else hide()
        }}
      >
        {children ?? g.term.toLowerCase()}
      </button>
      {open && (
        <span
          id={id}
          role="tooltip"
          className={`term-pop${pos.up ? ' term-pop-up' : ''}`}
          style={{ left: pos.left, top: pos.top }}
        >
          <b>{g.term}.</b> {g.plain}
          {g.pro && <span className="term-pro">{g.pro}</span>}
        </span>
      )}
    </span>
  )
}
