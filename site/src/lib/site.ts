/** The pages of the site: one Vite HTML entry each, served at BASE_URL + path. */
export const REPO = 'https://github.com/aarav-bhatnagar/MarketMakingSimulator'

export const PAGES = [
  { key: 'home', path: '', n: '', nav: 'Overview', title: 'Overview' },
  { key: 'simulator', path: 'simulator/', n: '', nav: 'Simulator', title: 'Simulator' },
  { key: 'data', path: 'market-data/', n: '1', nav: 'Data', title: 'Market data' },
  { key: 'engine', path: 'engine/', n: '2', nav: 'Engine', title: 'Matching engine and execution' },
  { key: 'strategy', path: 'strategy/', n: '3', nav: 'Strategy', title: 'Strategy and forecast' },
  { key: 'evaluation', path: 'evaluation/', n: '4', nav: 'Evaluation', title: 'Evaluation' },
  { key: 'evidence', path: 'evidence/', n: '', nav: 'Evidence', title: 'Evidence' },
  { key: 'notebook', path: 'notebook/', n: '', nav: 'Notebook', title: 'Lab notebook' },
] as const

export type PageKey = (typeof PAGES)[number]['key']

export const pageHref = (key: PageKey, hash = '') =>
  import.meta.env.BASE_URL + PAGES.find((p) => p.key === key)!.path + hash
