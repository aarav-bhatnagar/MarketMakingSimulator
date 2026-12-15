# ML-Enhanced Market Making Simulator

**C++20 · Python · LightGBM · React**

This project replays real Binance BTC and ETH order-book data in an event-driven C++ simulator. It runs an Avellaneda-Stoikov market maker that uses LightGBM order-book-imbalance signals. The simulator models latency, exchange fees, queue-aware fills and inventory risk, and evaluates the strategy out of sample with walk-forward validation and block-bootstrap confidence intervals.

> **Status:** in development. M0 (scaffold), M1 (data) and M2 (L2 order book) are complete. See the [milestones in SPEC.md](SPEC.md#12-milestones).
> **Live site:** [aarav-bhatnagar.github.io/MarketMakingSimulator](https://aarav-bhatnagar.github.io/MarketMakingSimulator/) (v1: real dataset figures; results pending M8)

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

| Document | What it's for |
|---|---|
| [docs/PROJECT.md](docs/PROJECT.md) | **Start here.** Design process, decisions, tools, testing, evaluation and results |
| [docs/RESEARCH.md](docs/RESEARCH.md) | Quant research: issues with current strategies, hypothesis, where ML is applied, how LightGBM works and is used |
| [SPEC.md](SPEC.md) | Technical specification: data formats, execution model, strategy, validation protocol, milestones |
| [CLAUDE.md](CLAUDE.md) | Conventions and rules for development, used by Claude Code |
| [PROMPT.md](PROMPT.md) | Reusable prompt that drives an implementation session milestone by milestone |
| [.claude/agents/](.claude/agents/) | Sub-agents: data, C++ engine, quant research, front end, backtest auditor |

## Repository map

| Path | Contents |
|---|---|
| [cpp/include/mmsim/](cpp/include/mmsim/), [cpp/src/](cpp/src/) | Portable C++20 engine core: L2 book, L3 matching engine, execution sim, features, strategy |
| [cpp/apps/](cpp/apps/) | Executables: `mmsim` (backtest), `featdump` (features), `bench` (L2 replay throughput), `mebench` (matching-engine benchmarks) |
| [cpp/tests/](cpp/tests/) | doctest unit tests |
| [python/mmml/](python/mmml/) | Data pipeline, LightGBM training, walk-forward, bootstrap, reports, site export |
| [python/tests/](python/tests/) | pytest tests |
| [site/](site/) | React + TypeScript + Vite results site and replay theater |
| [configs/](configs/) | Backtest configurations (JSON) |
| [external/](external/) | Vendored single-header libraries (doctest, nlohmann/json) |
| `data/`, `results/` | Market data and run outputs (gitignored) |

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
