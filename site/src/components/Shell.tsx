import type { ReactNode } from 'react'
import { PAGES, REPO, pageHref, type PageKey } from '../lib/site'
import { setTheme, useTheme } from '../lib/theme'

function Nav({ page }: { page: PageKey }) {
  const dark = useTheme() === 'dark'
  return (
    <header className="site-header">
      <div className="wrap header-row">
        <a className="brand" href={pageHref('home')}>
          mm/sim <span>· working paper</span>
        </a>
        <nav aria-label="Primary" className="primary-nav">
          {PAGES.map((p) => (
            <a key={p.key} href={pageHref(p.key)} aria-current={p.key === page ? 'page' : undefined}>
              {p.nav}
            </a>
          ))}
        </nav>
        <button
          type="button"
          className="theme-toggle"
          aria-pressed={dark}
          aria-label="Dark theme"
          title={dark ? 'Switch to light theme' : 'Switch to dark theme'}
          onClick={() => setTheme(dark ? 'light' : 'dark')}
        >
          <svg width="18" height="18" viewBox="0 0 16 16" aria-hidden="true">
            <circle cx="8" cy="8" r="6.5" fill="none" stroke="currentColor" strokeWidth="1.3" />
            <path d="M8 1.5a6.5 6.5 0 0 1 0 13z" fill="currentColor" />
          </svg>
        </button>
      </div>
    </header>
  )
}

export function Shell({ page, children }: { page: PageKey; children: ReactNode }) {
  return (
    <div className="paper" id="top">
      <a className="skip-link" href="#main">
        Skip to content
      </a>
      <Nav page={page} />
      <main id="main">{children}</main>
      <footer className="site-footer">
        <div className="wrap footer-row">
          <span>Aarav Bhatnagar, 2026</span>
          <a href={REPO}>Source code</a>
          <a href={`${REPO}/blob/main/docs/PROJECT.md`}>Design report</a>
          <a href={`${REPO}/blob/main/docs/RESEARCH.md`}>Research note</a>
        </div>
      </footer>
    </div>
  )
}

/** A detail page: headline, one-line summary, content, and previous / next links. */
export function DetailPage({ page, headline, summary, children }: { page: PageKey; headline: string; summary: ReactNode; children: ReactNode }) {
  const i = PAGES.findIndex((p) => p.key === page)
  const me = PAGES[i]
  const prev = PAGES[i - 1]
  const next = PAGES[i + 1]
  return (
    <Shell page={page}>
      <div className="wrap detail">
        <div className="detail-head">
          {me.n && (
            <span className="sec-n" aria-hidden="true">
              {me.n}
            </span>
          )}
          <div>
            {me.n && <div className="kicker">{me.title}</div>}
            <h1>{headline}</h1>
            <p className="summary">{summary}</p>
          </div>
        </div>
        {children}
        <nav className="pager" aria-label="Previous and next page">
          <a href={pageHref(prev.key)} rel="prev">
            <span>Previous</span>
            {prev.title}
          </a>
          {next ? (
            <a href={pageHref(next.key)} rel="next">
              <span>Next</span>
              {next.title}
            </a>
          ) : (
            <a href={pageHref('home')}>
              <span>Back to</span>
              Overview
            </a>
          )}
        </nav>
      </div>
    </Shell>
  )
}
