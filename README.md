# ML-Enhanced Market Making Simulator

**C++20 · Python · LightGBM · React**

This project replays real Binance BTC and ETH order-book data in an event-driven C++ simulator. It runs an Avellaneda-Stoikov market maker that uses LightGBM order-book-imbalance signals. The simulator models latency, exchange fees, queue-aware fills and inventory risk, and evaluates the strategy out of sample with walk-forward validation and block-bootstrap confidence intervals.

> **Status:** in development. M0 (scaffold) is complete. See the [milestones in SPEC.md](SPEC.md#12-milestones).
> **Live site:** *coming with the F1 front-end track.*

## Headline results

| Claim | Result | Evidence |
|---|---|---|
| L2 book rebuild throughput (10M+ BTC/ETH updates) | *pending M9* | run ID |
| Matching engine: orders/s; p50/p99 add-order latency (v0 → optimised) | *pending M3* | run ID |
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

Data download, conversion and backtest commands will be added here as milestones M1–M7 land.
