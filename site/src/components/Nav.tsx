import { useEffect, useState } from 'react'

export interface TocItem {
  n: string
  title: string
  body: string
}

const REPO = 'https://github.com/aarav-bhatnagar/MarketMakingSimulator'

/**
 * Sticky header (as in the mockup) plus a scroll-spy section rail. The rail
 * appears once the reader is inside §1–§8 or the notebook, overlays the page
 * (no layout shift) and marks the current section with aria-current.
 */
export function Nav({ toc }: { toc: TocItem[] }) {
  const [active, setActive] = useState<string>('')

  useEffect(() => {
    const ids = ['abstract', 'contents', ...toc.map((t) => 's' + t.n), 'notebook']
    const els = ids.map((id) => document.getElementById(id)).filter((e): e is HTMLElement => !!e)
    if (!els.length || typeof IntersectionObserver === 'undefined') return
    const visible = new Map<string, boolean>()
    const io = new IntersectionObserver(
      (entries) => {
        for (const e of entries) visible.set(e.target.id, e.isIntersecting)
        // the first section (in document order) crossing the reading line wins
        const hit = ids.find((id) => visible.get(id))
        if (hit) setActive(hit)
      },
      { rootMargin: '-30% 0px -60% 0px' },
    )
    els.forEach((el) => io.observe(el))
    return () => io.disconnect()
  }, [toc])

  const inBody = active.startsWith('s') || active === 'notebook'
  const current = toc.find((t) => 's' + t.n === active)

  return (
    <header className="site-header">
      <div className="wrap header-row">
        <a className="brand" href="#top">
          mm/sim <span>· research log</span>
        </a>
        <nav aria-label="Primary" className="primary-nav">
          <a href="#abstract" aria-current={active === 'abstract' ? 'location' : undefined}>
            Abstract
          </a>
          <a href="#contents" aria-current={active === 'contents' ? 'location' : undefined}>
            Contents
          </a>
          <a href="#notebook" aria-current={active === 'notebook' ? 'location' : undefined}>
            Lab notebook
          </a>
          <a href={REPO}>Code</a>
        </nav>
      </div>
      <nav aria-label="Sections" className={'rail' + (inBody ? ' rail-on' : '')}>
        <div className="wrap rail-row">
          <span className="rail-current" aria-hidden="true">
            {current ? `§${current.n} ${current.title}` : active === 'notebook' ? 'Lab notebook' : ''}
          </span>
          <ol>
            {toc.map((t) => {
              const on = 's' + t.n === active
              return (
                <li key={t.n}>
                  <a
                    href={'#s' + t.n}
                    aria-current={on ? 'location' : undefined}
                    aria-label={`§${t.n} ${t.title}`}
                    title={t.title}
                  >
                    §{t.n}
                  </a>
                </li>
              )
            })}
          </ol>
        </div>
      </nav>
    </header>
  )
}
