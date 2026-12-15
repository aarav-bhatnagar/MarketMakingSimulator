import { StrictMode, type ReactNode } from 'react'
import { flushSync } from 'react-dom'
import { createRoot } from 'react-dom/client'
// Self-hosted fonts (fontsource). Each CSS file declares per-subset faces with
// unicode-range, so a browser downloads only the subsets the page uses.
import '@fontsource-variable/newsreader/opsz.css'
import '@fontsource/inter/400.css'
import '@fontsource/inter/500.css'
import '@fontsource/inter/600.css'
import '@fontsource/ibm-plex-mono/400.css'
import '@fontsource/ibm-plex-mono/500.css'
import '../index.css'

export function mount(page: ReactNode) {
  const root = createRoot(document.getElementById('root')!)
  flushSync(() => root.render(<StrictMode>{page}</StrictMode>))
  // The page exists only now, so a #fragment in the URL is applied here.
  const id = decodeURIComponent(location.hash.slice(1))
  if (id) document.getElementById(id)?.scrollIntoView({ behavior: 'instant' })
}
