import { resolve } from 'node:path'
import react from '@vitejs/plugin-react'
import { defineConfig, type Plugin } from 'vite'
import { checkDemo } from './scripts/check-demo.mjs'
import { checkResults } from './scripts/check-results.mjs'

/** Fails the build unless public/ and the output hold only synthetic market data, and results that follow the publication rules. */
function dataGuard(): Plugin {
  let publicDir = ''
  let outDir = ''
  return {
    name: 'data-guard',
    apply: 'build',
    configResolved(c) {
      publicDir = c.publicDir
      outDir = c.build.outDir
    },
    buildStart() {
      checkDemo(publicDir)
      checkResults(publicDir)
    },
    closeBundle(error) {
      if (error) return
      checkDemo(outDir)
      checkResults(outDir)
    },
  }
}

/** <head> tags shared by every page, including the script that sets the theme before first paint. */
const HEAD = `<meta charset="UTF-8" />
    <link rel="icon" type="image/svg+xml" href="/favicon.svg" />
    <meta name="viewport" content="width=device-width, initial-scale=1.0" />
    <meta name="color-scheme" content="light dark" />
    <meta name="theme-color" content="#FDFDFB" />
    <script>
      // Stored choice (header toggle), else the system preference.
      ;(function () {
        var t = null
        try {
          t = localStorage.getItem('mmsim-theme')
        } catch (e) {}
        if (t !== 'light' && t !== 'dark') t = matchMedia('(prefers-color-scheme: dark)').matches ? 'dark' : 'light'
        document.documentElement.setAttribute('data-theme', t)
      })()
    </script>`

function pageHead(): Plugin {
  return {
    name: 'page-head',
    transformIndexHtml: { order: 'pre', handler: (html) => html.replace(/<!-- head:.*?-->/, () => HEAD) },
  }
}

const html = (dir: string) => resolve(import.meta.dirname, dir, 'index.html')

// base must match the GitHub Pages path: https://<user>.github.io/MarketMakingSimulator/
export default defineConfig({
  base: '/MarketMakingSimulator/',
  plugins: [react(), pageHead(), dataGuard()],
  // One HTML entry per page, so every URL works when opened directly (see src/lib/site.ts).
  build: {
    rolldownOptions: {
      input: {
        home: html('.'),
        simulator: html('simulator'),
        evidence: html('evidence'),
        data: html('market-data'),
        engine: html('engine'),
        strategy: html('strategy'),
        evaluation: html('evaluation'),
        notebook: html('notebook'),
      },
    },
  },
})
