import react from '@vitejs/plugin-react'
import { defineConfig, type Plugin } from 'vite'
import { checkDemo } from './scripts/check-demo.mjs'

/** Fails the build unless the only market data in public/ and in the output is synthetic. */
function demoDataGuard(): Plugin {
  let publicDir = ''
  let outDir = ''
  return {
    name: 'demo-data-guard',
    apply: 'build',
    configResolved(c) {
      publicDir = c.publicDir
      outDir = c.build.outDir
    },
    buildStart() {
      checkDemo(publicDir)
    },
    closeBundle(error) {
      if (!error) checkDemo(outDir)
    },
  }
}

// base must match the GitHub Pages path: https://<user>.github.io/MarketMakingSimulator/
export default defineConfig({
  base: '/MarketMakingSimulator/',
  plugins: [react(), demoDataGuard()],
})
