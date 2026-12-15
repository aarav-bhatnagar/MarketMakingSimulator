# ML-Enhanced Market Making Simulator

### 👉 **[Read the interactive write-up →](https://aarav-bhatnagar.github.io/MarketMakingSimulator/)**

[![Site](https://img.shields.io/badge/site-live-2b6cb0)](https://aarav-bhatnagar.github.io/MarketMakingSimulator/)
[![Deploy](https://github.com/aarav-bhatnagar/MarketMakingSimulator/actions/workflows/pages.yml/badge.svg)](https://github.com/aarav-bhatnagar/MarketMakingSimulator/actions/workflows/pages.yml)
![C++20](https://img.shields.io/badge/C%2B%2B-20-00599C) ![Python](https://img.shields.io/badge/Python-3.14-3776AB) ![LightGBM](https://img.shields.io/badge/LightGBM-4.7-9cf) ![React](https://img.shields.io/badge/React-TS-61DAFB)

**Does a machine-learned order-book signal make a market maker more profitable once realistic latency, fees and queue position are modelled?**

This project replays real Binance BTC and ETH order-book data in an event-driven C++ simulator. It runs an Avellaneda-Stoikov market maker that uses LightGBM order-book-imbalance signals. The simulator models latency, exchange fees, queue-aware fills and inventory risk, and evaluates the strategy out of sample with walk-forward validation and block-bootstrap confidence intervals.

The **[project site](https://aarav-bhatnagar.github.io/MarketMakingSimulator/)** is the best place to start. It explains the problem, the method and the results with interactive figures, for newcomers and practitioners alike. This repository holds the code and the full technical record.

> **Status:** in development. Complete: data (M1), L2 order book (M2), L3 matching engine (M3), execution simulator (M4), features (M6). In progress: Avellaneda-Stoikov baseline (M5), LightGBM walk-forward (M7). See the [milestones](SPEC.md#12-milestones).

## Headline results

| Claim | Result | Evidence |
|---|---|---|
| Real market data replayed | **2.66B events** (2.58B L2 updates + 87M trades), 24 BTC/ETH days, Dec 2024 → Nov 2025 | [data summary](results/summary/data_summary.md) |
| L2 book correctness | **0 mismatches** against exchange snapshots on all 24 days | `validate` (M2), [PROJECT §6.1](docs/PROJECT.md#61-l2-order-book-m2) |
| L2 book rebuild throughput (10M+ BTC/ETH updates) | *pending M9* | run ID |
| Matching engine: ops/s (v0 → optimised), real BTC L3 flow | 3.3M → 23.4M ops/s (preliminary, busy machine; re-measured in M9) | `results/m3/` |
| Out-of-sample net Sharpe, AS → AS + LightGBM (95% CI) | *pending M8* | run ID |

Numbers are filled only from logged, reproducible runs. See [docs/PROJECT.md §11](docs/PROJECT.md#11-results).

## Documentation

| Read this | For |
|---|---|
| 🌐 [**Project site**](https://aarav-bhatnagar.github.io/MarketMakingSimulator/) | **Start here.** Interactive explanation of the method and results |
| [docs/PROJECT.md](docs/PROJECT.md) | Design and evaluation report: decisions, testing, performance, results with run IDs |
| [docs/RESEARCH.md](docs/RESEARCH.md) | Quant research note: hypothesis, features, how LightGBM is used |
| [SPEC.md](SPEC.md) | Technical specification: data formats, execution model, validation protocol, milestones |

<details><summary>Development tooling (Claude Code)</summary>

| File | Purpose |
|---|---|
| [CLAUDE.md](CLAUDE.md) | Conventions and rules for development sessions |
| [.claude/PROMPT.md](.claude/PROMPT.md) | Reusable prompt that drives a session milestone by milestone |
| [.claude/agents/](.claude/agents/) | Sub-agents: data, C++ engine, quant research, front end, backtest auditor |

</details>

## Repository map

```
cpp/
  include/mmsim/, src/   portable C++20 engine core: L2 book, L3 matching engine,
                         execution sim, features, strategy, signal stream
  apps/                  executables: featdump, validate, bench, mebench, execsmoke, mkevt (mmsim lands with M5)
  benchmarks/            Google Benchmark micro-benchmarks
  tests/                 doctest unit tests
python/
  mmml/data/             Tardis download, .evt conversion, validation
  mmml/ml/               labels, LightGBM training, walk-forward, .sig writer
  mmml/stats/            Sharpe, block bootstrap, day-level tests
  tests/                 pytest tests
site/                    React + TypeScript + Vite project site (GitHub Pages)
docs/                    PROJECT.md, RESEARCH.md, images/
configs/                 backtest configurations (JSON)
results/summary/         committed result summaries (other run outputs are gitignored)
scripts/                 local batch jobs
external/                vendored third-party code (doctest, nlohmann/json, Google Benchmark)
data/                    market data (gitignored, regenerate with the quickstart)
```

## Quickstart (Windows)

Prerequisites:
- Visual Studio 2026 Build Tools (MSVC);
- Python 3.14;
- Node 24.

```bat
:: C++ engine: release apps + unit tests
.\build.bat all

:: Python environment
%LOCALAPPDATA%\Python\bin\python.exe -m venv .venv
.venv\Scripts\python -m pip install -r requirements.txt
.venv\Scripts\python -m pytest -q

:: Website (dev server)
npm --prefix site install
npm --prefix site run dev
```

Market data (about 16 GB download, 85 GB converted; it lives in the gitignored `data/` folder):

```bat
set PYTHONPATH=python
:: Download 24 days of Binance BTC/ETH L2 + trades (Tardis.dev free samples)
.venv\Scripts\python -m mmml.data.download --symbols BTCUSDT ETHUSDT --start 2024-12 --end 2025-11
:: Convert to the binary .evt format and write the summary table
.venv\Scripts\python -m mmml.data.convert
.venv\Scripts\python -m mmml.data.summary
:: Rebuild the L2 book on every day and check it against the snapshots
bin\release\validate.exe data\bin\BTCUSDT_20250601.evt
```

Backtest commands will be added here as milestones M4–M7 land.
