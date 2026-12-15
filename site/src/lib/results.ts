import { useEffect, useState } from 'react'
import { RESULTS_SCHEMA_VERSION, type GridCell, type GridStudy, type Results, type SeriesFile } from '../data/types'

/** A file under data/: null while loading, 'error' if it is missing or has another schema. */
function useData<T extends { schema_version: number }>(file: string | null): T | null | 'error' {
  const [got, setGot] = useState<{ file: string; data: T | 'error' } | null>(null)
  useEffect(() => {
    if (!file) return
    let live = true
    fetch(`${import.meta.env.BASE_URL}data/${file}`)
      .then((r) => (r.ok ? r.json() : Promise.reject(new Error(String(r.status)))))
      .then((data: T) => live && setGot({ file, data: data.schema_version === RESULTS_SCHEMA_VERSION ? data : 'error' }))
      .catch(() => live && setGot({ file, data: 'error' }))
    return () => {
      live = false
    }
  }, [file])
  return got && got.file === file ? got.data : null
}

export const useResults = () => useData<Results>('results.json')
export const useSeries = (file: string | null) => useData<SeriesFile>(file)

/** The settings of the width x risk-aversion grid, without the one-factor checks. */
export const mainCells = (s: GridStudy) => s.cells.filter((c) => c.requote_bps === 0 && c.max_age_s === 5)
export const uniq = (v: number[]) => [...new Set(v)].sort((a, b) => a - b)

/** What the visitor has picked. */
export interface Selection {
  symbol: string
  width: number
  gamma: number
}

/** Enough fills on every day to judge the setting. */
export const eligible = (c: GridCell, floor: number) => c.min_fills >= floor

/** 1234.56 -> "1,235" or "1,234.6", with a true minus sign and an optional plus. Ties round as in Python, so the numbers equal results/summary. */
export function fmt(v: number, digits = 0, plus = false): string {
  const s = Math.abs(v).toLocaleString('en-US', { minimumFractionDigits: digits, maximumFractionDigits: digits, roundingMode: 'halfEven' } as Intl.NumberFormatOptions)
  const zero = Number(s.replaceAll(',', '')) === 0
  return (zero ? '' : v < 0 ? '−' : plus ? '+' : '') + s
}

const MON = ['Jan', 'Feb', 'Mar', 'Apr', 'May', 'Jun', 'Jul', 'Aug', 'Sep', 'Oct', 'Nov', 'Dec']
/** "2025-03-01" -> "1 Mar 2025" */
export const fmtDate = (d: string) => `${Number(d.slice(8))} ${MON[Number(d.slice(5, 7)) - 1]} ${d.slice(0, 4)}`
