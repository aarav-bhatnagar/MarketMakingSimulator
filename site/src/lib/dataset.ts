import { useEffect, useState } from 'react'
import { DATASET_SCHEMA_VERSION, type Dataset } from '../data/types'

/** data/dataset.json: null while loading, 'error' if it is missing or has another schema. */
export function useDataset(): Dataset | null | 'error' {
  const [ds, setDs] = useState<Dataset | null | 'error'>(null)
  useEffect(() => {
    let live = true
    fetch(`${import.meta.env.BASE_URL}data/dataset.json`)
      .then((r) => (r.ok ? r.json() : Promise.reject(new Error(String(r.status)))))
      .then((j: Dataset) => {
        if (j.schema_version !== DATASET_SCHEMA_VERSION) throw new Error('dataset.json schema mismatch')
        if (live) setDs(j)
      })
      .catch(() => live && setDs('error'))
    return () => {
      live = false
    }
  }, [])
  return ds
}
