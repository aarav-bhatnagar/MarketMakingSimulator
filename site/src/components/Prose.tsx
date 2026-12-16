import type { ReactNode } from 'react'

/** Centered display equation block (monospace lines between rules). */
export function Equation({ lines, label }: { lines: ReactNode[]; label: string }) {
  return (
    <div className="equation" role="math" aria-label={label}>
      {lines.map((l, i) => (
        <div key={i}>{l}</div>
      ))}
    </div>
  )
}

/** Titled table with the paper's rules. Rows: first cell is the row header. */
export function Table({
  title,
  columns,
  rows,
  mono = false,
  dense = false,
  stack = false,
}: {
  title: string
  columns: string[]
  rows: ReactNode[][]
  /** Set every cell after the first in monospace, right-aligned (numbers). */
  mono?: boolean
  dense?: boolean
  /** On phones, show each row as a block with the column names inside, instead of scrolling. */
  stack?: boolean
}) {
  const id = 't-' + title.toLowerCase().replace(/[^a-z0-9]+/g, '-')
  return (
    <div className="table-block">
      <h3 id={id}>{title}</h3>
      <div className="table-scroll" tabIndex={0} role="region" aria-labelledby={id}>
        <table className={`kt${mono ? ' kt-num' : ''}${dense ? ' kt-dense' : ''}${stack ? ' kt-stack' : ''}`} aria-labelledby={id}>
          <thead>
            <tr>
              {columns.map((c) => (
                <th key={c} scope="col">
                  {c}
                </th>
              ))}
            </tr>
          </thead>
          <tbody>
            {rows.map((r, i) => (
              <tr key={i}>
                {r.map((c, k) =>
                  k ? (
                    <td key={k} data-label={stack ? columns[k] : undefined}>
                      {stack ? <div>{c}</div> : c}
                    </td>
                  ) : (
                    <th key={k} scope="row">
                      {c}
                    </th>
                  ),
                )}
              </tr>
            ))}
          </tbody>
        </table>
      </div>
    </div>
  )
}

/** A visible placeholder for a number that does not exist yet. */
export function Pending({ children }: { children: ReactNode }) {
  return (
    <span className="pending-val" title="Pending: filled only from a logged run">
      {children}
    </span>
  )
}

/** Collapsible box with the rigorous detail, closed by default. */
export function ForPractitioners({ title, children }: { title: string; children: ReactNode }) {
  return (
    <details className="pract">
      <summary>
        <span className="pract-k">For practitioners</span> {title}
      </summary>
      <div className="pract-body">{children}</div>
    </details>
  )
}

/** Large numerals over short labels, on the paper's rule. */
export function Stats({ items }: { items: { v: ReactNode; k: ReactNode }[] }) {
  return (
    <dl className="stats">
      {items.map((s, i) => (
        <div key={i}>
          <dt>{s.k}</dt>
          <dd>{s.v}</dd>
        </div>
      ))}
    </dl>
  )
}
