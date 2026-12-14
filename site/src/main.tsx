import { StrictMode } from 'react'
import { createRoot } from 'react-dom/client'
// Self-hosted fonts (fontsource). Each CSS file declares per-subset faces with
// unicode-range, so a browser downloads only the subsets the page uses.
import '@fontsource-variable/newsreader/opsz.css'
import '@fontsource-variable/newsreader/opsz-italic.css'
import '@fontsource/inter/400.css'
import '@fontsource/inter/500.css'
import '@fontsource/inter/600.css'
import '@fontsource/ibm-plex-mono/400.css'
import '@fontsource/ibm-plex-mono/500.css'
import './index.css'
import Paper from './pages/Paper.tsx'

createRoot(document.getElementById('root')!).render(
  <StrictMode>
    <Paper />
  </StrictMode>,
)
