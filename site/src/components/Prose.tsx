import type { ReactNode } from 'react'

/** Margin note. `tone="risk"` is the vermilion "What could go wrong" variant. */
export function SideNote({ title, tone = 'note', children }: { title: string; tone?: 'note' | 'risk'; children: ReactNode }) {
  return (
    <div className={`sidenote sidenote-${tone}`}>
      <b>{title}</b> {children}
    </div>
  )
}

/** The aside column that holds margin notes; it wraps under the text on narrow screens. */
export function Margin({ children }: { children: ReactNode }) {
  return <aside className="margin">{children}</aside>
}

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

/** Numbered table with the paper's rules ("TABLE n" kicker + title). */
export function Table({
  n,
  title,
  columns,
  children,
}: {
  n: number
  title: string
  columns: { label: string; width: string }[]
  children: ReactNode
}) {
  const id = `table-${n}-title`
  return (
    <div className="table-block">
      <div className="kicker-mono">TABLE {n}</div>
      <h3 id={id}>{title}</h3>
      <div className="table-scroll" tabIndex={0} role="region" aria-labelledby={id}>
        <table className="kt" aria-labelledby={id}>
          <thead>
            <tr>
              {columns.map((c) => (
                <th key={c.label} scope="col" style={{ width: c.width }}>
                  {c.label}
                </th>
              ))}
            </tr>
          </thead>
          <tbody>{children}</tbody>
        </table>
      </div>
    </div>
  )
}

export function NotebookEntry({ date, title, children }: { date: string; title: string; children: ReactNode }) {
  return (
    <li className="nb-entry">
      <time className="nb-date" dateTime={date}>
        {date}
      </time>
      <div className="nb-body">
        <div className="nb-title">{title}</div>
        <div className="nb-text">{children}</div>
      </div>
    </li>
  )
}

/** A visible placeholder for a number that does not exist yet. */
export function Pending({ children, until }: { children: ReactNode; until: string }) {
  return (
    <span className="pending-val" title={`Pending ${until}: filled only from a logged run`}>
      {children}
    </span>
  )
}

/** Plain-English lead-in at the top of a section: no jargon, 2-3 sentences. */
export function LeadIn({ children }: { children: ReactNode }) {
  return (
    <div className="lead-in">
      <span className="lead-in-k">In plain English</span>
      <p>{children}</p>
    </div>
  )
}

/** Collapsible box with the rigorous detail, closed by default. */
export function ForPractitioners({ title, children }: { title: string; children: ReactNode }) {
  return (
    <details className="pract">
      <summary>
        <span className="pract-k">For practitioners</span> <span className="pract-t">{title}</span>
      </summary>
      <div className="pract-body">{children}</div>
    </details>
  )
}
