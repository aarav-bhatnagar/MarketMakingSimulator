import { useCallback, useEffect, useId, useRef, useState, type ReactNode } from 'react'

// Glossary terms with a hover / tap / focus popover. Each entry has a plain
// sentence for newcomers and, where useful, a precise one for practitioners.

const GLOSSARY = {
  book: {
    term: 'Order book',
    plain: 'The list of everyone currently waiting to buy (bids) and to sell (asks), grouped by price.',
    pro: 'Here the L2 book: aggregate size per price level, rebuilt from Binance incremental depth updates and snapshots.',
  },
  bidask: {
    term: 'Bid and ask',
    plain: 'The bid is the best price someone will pay right now; the ask is the cheapest price someone will sell at.',
  },
  spread: {
    term: 'Spread',
    plain: 'The gap between the best ask and the best bid. A market maker earns it by buying at the bid and selling at the ask.',
    pro: 'Measured in ticks. BTCUSDT and ETHUSDT usually trade at a one-tick spread.',
  },
  mid: {
    term: 'Mid-price',
    plain: 'Halfway between the best bid and the best ask: the usual "fair price right now".',
  },
  tick: {
    term: 'Tick',
    plain: 'The smallest price step the exchange allows (0.1 USDT for BTCUSDT, 0.01 for ETHUSDT).',
    pro: 'Prices are integer ticks inside the engine; no floating-point price ever reaches the book or the matching logic.',
  },
  queue: {
    term: 'Queue priority',
    plain: 'At one price, orders are filled first come, first served. Joining late means waiting behind everyone already there.',
    pro: 'Price-time (FIFO) priority. We rebuild exchange liquidity as phantom L3 orders so our order waits behind real volume.',
  },
  adverse: {
    term: 'Adverse selection',
    plain: 'Getting filled mostly when it hurts: someone sells to you just before the price drops, because they knew more.',
    pro: 'Measured as the mid move 1 s after each of our fills, signed against us.',
  },
  inventory: {
    term: 'Inventory risk',
    plain: 'A market maker that has bought more than it sold owns coins whose price can fall. The position is the risk.',
    pro: 'Controlled by the AS reservation-price skew, a hard limit |q| ≤ q_max, and an end-of-day exit cost.',
  },
  sharpe: {
    term: 'Sharpe ratio',
    plain: 'Average profit divided by how much profit wobbles. Higher means steadier money, not just more money.',
    pro: 'mean / sd of 1-minute net PnL, annualised by √525,600, over all test days concatenated.',
  },
  oos: {
    term: 'Out-of-sample',
    plain: 'Tested on data the model never saw while it was built or tuned, like an exam with unseen questions.',
  },
  walkforward: {
    term: 'Walk-forward',
    plain: 'Train on the past, test on the next day, then move one day forward and repeat. The model never peeks at the future.',
    pro: 'Expanding training window d1…d(i−2), tuning on d(i−1), test d(i) traded once with frozen parameters.',
  },
  bootstrap: {
    term: 'Bootstrap',
    plain: 'Estimating how uncertain a number is by recomputing it many times on reshuffled copies of the data.',
    pro: 'Stationary block bootstrap (Politis–Romano): random-length blocks keep the autocorrelation of minute PnL.',
  },
  gbm: {
    term: 'LightGBM / gradient boosting',
    plain: 'A forecaster built from many small yes/no decision trees, each one correcting the mistakes of the ones before.',
    pro: 'LightGBM 4.7, L2 objective, seeded and deterministic; tree count by early stopping on the validation day.',
  },
  obi: {
    term: 'Order-book imbalance',
    plain: 'Is there more waiting to buy than to sell near the price? Lots more buyers often means the price is about to tick up.',
    pro: 'OBI_n = (Σbid_n − Σask_n)/(Σbid_n + Σask_n) over the top n levels, in lots; ranges from −1 to +1.',
  },
  latency: {
    term: 'Latency',
    plain: 'The delay between deciding to act and the exchange seeing it. In that gap the market can move against you.',
    pro: '5 ms entry latency with jitter (swept to ≥ 50 ms); real feed latency replayed from exchange vs receipt timestamps.',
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
