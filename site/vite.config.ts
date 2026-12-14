import react from '@vitejs/plugin-react'
import { defineConfig } from 'vite'

// base must match the GitHub Pages path: https://<user>.github.io/MarketMakingSimulator/
export default defineConfig({
  base: '/MarketMakingSimulator/',
  plugins: [react()],
})
