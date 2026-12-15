/** The pages of the site: one Vite HTML entry each, served at BASE_URL + path. */
export const REPO = 'https://github.com/aarav-bhatnagar/MarketMakingSimulator'

export const PAGES = [
  { key: 'home', path: '', n: '', nav: 'Overview', title: 'Overview' },
  { key: 'data', path: 'market-data/', n: '1', nav: 'Data', title: 'Data and order book' },
  { key: 'engine', path: 'engine/', n: '2', nav: 'Engine', title: 'Matching engine and execution' },
  { key: 'strategy', path: 'strategy/', n: '3', nav: 'Strategy', title: 'Strategy and signal' },
  { key: 'evaluation', path: 'evaluation/', n: '4', nav: 'Evaluation', title: 'Evaluation and results' },
  { key: 'notebook', path: 'notebook/', n: '', nav: 'Notebook', title: 'Lab notebook' },
] as const

export type PageKey = (typeof PAGES)[number]['key']

export const pageHref = (key: PageKey, hash = '') =>
  import.meta.env.BASE_URL + PAGES.find((p) => p.key === key)!.path + hash
