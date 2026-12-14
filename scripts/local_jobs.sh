#!/usr/bin/env bash
# Unsupervised local job queue. Each step logs to data/logs/; a short summary goes to data/logs/local_jobs_summary.txt
cd "$(dirname "$0")/.."
export PYTHONPATH=python PYTHONIOENCODING=utf-8
PY=.venv/Scripts/python
S=data/logs/local_jobs_summary.txt; : > $S
step() { local name=$1; shift; local t0=$(date +%s); "$@" > data/logs/job_$name.log 2>&1; local rc=$?; echo "$name rc=$rc $(( $(date +%s)-t0 ))s :: $(tail -1 data/logs/job_$name.log)" >> $S; }
step cadence   $PY -m mmml.data.cadence data/bin/BTCUSDT_20241201.evt data/bin/ETHUSDT_20241201.evt data/bin/BTCUSDT_20250801.evt
# Dev-days-only signal study: d1..d4 per symbol, fold = train d1-d2, val d3, "test" d4 (a dev day). Separate ledger and runs dir.
for m in lgbm ridge; do for h in 1s 5s; do
  step dev_${m}_${h} $PY -m mmml.ml.walkforward --symbols BTCUSDT ETHUSDT --horizon $h --model $m \
     --exp-id dev-$m-$h --feature-dir data/features_dev --runs-dir results/dev_runs --ledger results/dev_ledger.jsonl \
     --min-test-index 4 --num-threads 8 --tradable-latency 6ms
done; done
step dev_lgbm_obi $PY -m mmml.ml.walkforward --symbols BTCUSDT ETHUSDT --horizon 1s --model lgbm --features obi \
     --exp-id dev-lgbm-1s-obi --feature-dir data/features_dev --runs-dir results/dev_runs --ledger results/dev_ledger.jsonl \
     --min-test-index 4 --num-threads 8
step dev_shuffle $PY -m mmml.ml.walkforward --symbols BTCUSDT ETHUSDT --horizon 1s --model lgbm --control shuffle \
     --exp-id dev-lgbm-1s-shuffle --feature-dir data/features_dev --runs-dir results/dev_runs --ledger results/dev_ledger.jsonl \
     --min-test-index 4 --num-threads 8
step hashes $PY -m mmml.data.hashes
echo DONE >> $S
