import { useState } from 'react'
import type { GridStudy } from '../data/types'
import { CellDetail } from '../figures/CellDetail'
import { WidthChart } from '../figures/WidthChart'
import { eligible, fmt, mainCells, uniq, type Selection } from '../lib/results'
import { Figure } from './Figure'
import { ForPractitioners, Table } from './Prose'

/** The eligible setting with the highest mean net PnL on the first symbol. */
function startAt(s: GridStudy): Selection {
  const cells = mainCells(s).filter((c) => c.symbol === s.symbols[0])
  const ok = cells.filter((c) => eligible(c, s.fill_floor))
  const best = (ok.length ? ok : cells).reduce((a, b) => (b.mean.net > a.mean.net ? b : a))
  return { symbol: best.symbol, width: best.width_bps, gamma: best.gamma_per_bp }
}

interface ChoiceProps<T> {
  label: string
  options: T[]
  value: T
  onChange: (v: T) => void
}

function Choice<T extends string | number>({ label, options, value, onChange }: ChoiceProps<T>) {
  return (
    <div className="pick" role="group" aria-label={label}>
      <span className="ctl-label">{label}</span>
      <div className="seg-group">
        {options.map((o) => (
          <button key={o} type="button" className="btn btn-seg" aria-pressed={o === value} onClick={() => onChange(o)}>
            {o}
          </button>
        ))}
      </div>
    </div>
  )
}

/** The finding, counted from the exported settings. */
export function Finding({ study }: { study: GridStudy }) {
  const ok = study.cells.filter((c) => eligible(c, study.fill_floor))
  const won = ok.filter((c) => c.mean.net > 0).length
  const up = study.cells.filter((c) => c.mean.net > 0).length
  return (
    <p>
      Across both symbols, {ok.length} of {study.cells.length} settings had at least {study.fill_floor} fills on every development day, and {won || 'none'} of
      them averaged a profit at base fees. Wider quotes average a profit in {up - won} cases, all on too few fills to judge. These days are for
      tuning; this is not the test result.
    </p>
  )
}

/** A parameter study: the width chart, then one setting in detail. */
export function DevResults({ study }: { study: GridStudy }) {
  const [sel, setSel] = useState(() => startAt(study))
  const main = mainCells(study)
  const cell = main.find((c) => c.symbol === sel.symbol && c.width_bps === sel.width && c.gamma_per_bp === sel.gamma)
  const rows = study.cells.filter((c) => c.symbol === sel.symbol)
  const run = <span className="run-id">Run {study.run_id}.</span>
  return (
    <>
      <Figure
        n="4.1"
        tag="Development data"
        caption={
          <>
            Mean net PnL per day in USDT, on a logarithmic scale beyond ±100. Avellaneda–Stoikov without the forecast, {study.dates.length}{' '}
            days, maker fee {study.maker_bps} bp. Select a width to open it below. {run}
          </>
        }
      >
        <WidthChart study={study} sel={sel} onSelect={setSel} />
      </Figure>
      <Figure
        n="4.2"
        tag="Development data"
        caption={
          <>
            One setting: the parts of net PnL, averaged over the days, and cumulative net PnL on each day in USDT, sampled every 10
            minutes from the start of scoring. {run}
          </>
        }
      >
        <div className="picks">
          <Choice label="Symbol" options={study.symbols} value={sel.symbol} onChange={(symbol) => setSel({ ...sel, symbol })} />
          <Choice
            label="Extra half-spread, bp"
            options={uniq(main.map((c) => c.width_bps))}
            value={sel.width}
            onChange={(width) => setSel({ ...sel, width })}
          />
          <Choice
            label="Risk aversion γ, per bp"
            options={uniq(main.map((c) => c.gamma_per_bp))}
            value={sel.gamma}
            onChange={(gamma) => setSel({ ...sel, gamma })}
          />
        </div>
        {cell && <CellDetail study={study} cell={cell} />}
      </Figure>
      <ForPractitioners title={`All ${rows.length} settings on ${sel.symbol}`}>
        <p>
          {fmt(study.runs)} full-day runs with {study.latency_ms} ms order latency and fees of {study.maker_bps} bp (maker) and{' '}
          {study.taker_bps} bp (taker). The extra half-spread is added to the Avellaneda–Stoikov one. The floor of {study.fill_floor} fills on
          every day was set before the grid ran, after two trial runs. The best of many settings is flattered by selection; no significance is
          claimed. Commit <code>{study.git_commit.slice(0, 7)}</code>
          {study.git_dirty && ', with uncommitted changes in the tree'}.
        </p>
        <Table
          title={`Settings on ${sel.symbol}, USDT per day`}
          mono
          dense
          columns={[
            'Extra, bp', 'γ', 'Requote', 'Max age', 'Net', 'Worst day', 'Best day', 'Fills', 'Fewest fills', 'Spread', 'Inventory', 'Maker fees',
            'Closing trade',
          ]}
          rows={rows.map((c) => [
            c.width_bps,
            c.gamma_per_bp,
            c.requote_bps ? `${c.requote_bps} bp` : '1 tick',
            `${c.max_age_s} s`,
            fmt(c.mean.net, 1),
            fmt(Math.min(...c.days.map((d) => d.net)), 1),
            fmt(Math.max(...c.days.map((d) => d.net)), 1),
            fmt(c.mean.fills),
            fmt(c.min_fills),
            fmt(c.mean.spread_capture, 1),
            fmt(c.mean.inventory, 1),
            fmt(-c.mean.maker_fees, 1),
            fmt(-c.mean.eod_exit, 1),
          ])}
        />
      </ForPractitioners>
    </>
  )
}
