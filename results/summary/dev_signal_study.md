# Dev-day signal study (2026-12-14) — DEV DAYS ONLY, not a test result

Features from `featdump` (M6); pipeline `mmml.ml.walkforward` (M7) on dev days only
(d1..d4 = 2024-12-01..2025-03-01 per symbol; one fold: train d1-d2, validate d3, evaluate d4).
Separate ledger `results/dev_ledger.jsonl`; run dirs in `results/dev_runs/`. Command: `scripts/local_jobs.sh`.

| run | BTC IC | BTC tradable IC (6 ms) | ETH IC | ETH tradable IC |
|---|---:|---:|---:|---:|
| LightGBM, h=1 s | 0.452 | 0.402 | 0.384 | 0.309 |
| Ridge, h=1 s | 0.438 | 0.390 | 0.378 | 0.304 |
| LightGBM OBI-only, h=1 s | 0.441 | – | 0.382 | – |
| LightGBM, h=5 s | 0.295 | 0.272 | 0.168 | 0.133 |
| Ridge, h=5 s | 0.291 | 0.268 | 0.166 | 0.130 |
| LightGBM, shuffled labels (control) | 0.017 | – | -0.021 | – |

Spearman IC on one dev evaluation day per symbol (n = 1 fold: indicative only).

**Reading:** order-book imbalance strongly predicts the next 1 s mid move, and the shuffled control is ~0,
so the pipeline is not leaking trivially. LightGBM adds little over a linear model and over OBI alone at this
stage. High IC on a 1 s mid move does not imply profit after a 2 bp maker fee: that is what M4/M5 test.
To check with the auditor: the large IC partly reflects mid changes that are mechanically forecast by L1 imbalance.

Depth-message cadence (A1-B3, `results/summary/depth_cadence.md`): distinct exchange timestamps of book
updates are ~51 ms apart (p50), not 100 ms.
