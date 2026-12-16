# ML-Enhanced Market Making Simulator

**[Read the interactive write-up](https://aarav-bhatnagar.github.io/MarketMakingSimulator/)**

[![Site](https://img.shields.io/badge/site-live-2b6cb0)](https://aarav-bhatnagar.github.io/MarketMakingSimulator/)
[![Deploy](https://github.com/aarav-bhatnagar/MarketMakingSimulator/actions/workflows/pages.yml/badge.svg)](https://github.com/aarav-bhatnagar/MarketMakingSimulator/actions/workflows/pages.yml)
![C++20](https://img.shields.io/badge/C%2B%2B-20-00599C) ![Python](https://img.shields.io/badge/Python-3.14-3776AB) ![LightGBM](https://img.shields.io/badge/LightGBM-4.7-9cf) ![React](https://img.shields.io/badge/React-TS-61DAFB)

**Does a machine-learned order-book signal make a market maker more profitable once realistic latency, fees and queue position are modelled?**

This project replays real Binance BTC and ETH order-book data in an event-driven C++ simulator. An Avellaneda-Stoikov market maker quotes in it, with and without LightGBM forecasts. The simulator models latency, exchange fees, queue position and inventory risk.

The **[project site](https://aarav-bhatnagar.github.io/MarketMakingSimulator/)** is the best place to start. It explains the problem and the method with interactive figures, and runs the same C++ engine in the browser.

[![The project site](docs/images/site_overview.png)](https://aarav-bhatnagar.github.io/MarketMakingSimulator/)

## Results

- **The price forecast is accurate but does not pay.** It predicts the next second well on every unseen day, yet the market maker lost more with it than without it, and both lost money after fees. There is no evidence of improvement. The test ran once on eight unseen dates (64 logged simulations, none repeated), with settings frozen beforehand ([final test](docs/PROJECT.md#the-final-test)).
- **The volatility forecast is a confirmed improvement.** LightGBM's error is **10.7% lower for BTC** and **8.5% lower for ETH** than the standard model's on almost three years of unseen data. This is a better forecast, not a trading profit ([study](results/summary/final_volatility.md)).

| Measure | Result |
|---|---|
| Market data replayed | **2.66 billion events** over 24 BTC and ETH days, December 2024 to November 2025 |
| Order-book accuracy | **No mismatch** with an independent reference book at 112.4 million checkpoints |
| Order-book replay speed | **135.2M events/s** over all 24 days |
| Matching engine on real BTC order flow | **19.6M operations/s**, 6.8 times the plain reference engine |
| Full backtest of one BTC day | **12.2 s** for 83 million events, 4 times faster than the first version |
| Automated tests | 167 C++ tests, also run under AddressSanitizer, and 259 Python tests |

Speeds are medians on an idle laptop (AMD Ryzen AI 9 HX 370); see the [benchmarks](results/summary/benchmarks.md).

[![The browser simulator](docs/images/site_simulator.png)](https://aarav-bhatnagar.github.io/MarketMakingSimulator/simulator/)

*The [browser simulator](https://aarav-bhatnagar.github.io/MarketMakingSimulator/simulator/) runs the C++ engine on a synthetic market. Its results are illustrative.*

## Documentation

| Document | Contents |
|---|---|
| [Project site](https://aarav-bhatnagar.github.io/MarketMakingSimulator/) | Interactive explanation and browser simulator |
| [Design and evaluation report](docs/PROJECT.md) | How it works, how it was checked, findings and limitations |
| [Research note](docs/RESEARCH.md) | Market-making background, hypothesis, features and LightGBM |
| [Specification](SPEC.md) | Data formats, execution rules and validation protocol |

## Repository map

```
cpp/
  include/mmsim/, src/   portable C++20 engine core: L2 book, L3 matching engine,
                         execution sim, features, strategy, signal stream
  apps/                  executables: mmsim, featdump, validate, bench, mebench, execsmoke, mkevt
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

Run a backtest on a development day:

```bat
bin\release\mmsim.exe configs\as_default.json data\bin\BTCUSDT_20241201.evt
```

Each run writes its settings, fills, profit and loss and summary to a new folder in `results/runs/`.
