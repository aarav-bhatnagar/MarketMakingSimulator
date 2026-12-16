# CLAUDE.md

ML-Enhanced Market Making Simulator. This is a C++20 event-driven L2 simulator for BTC/ETH (Tardis data), with an Avellaneda-Stoikov quoter and LightGBM signals, a walk-forward study, and a React results site. **SPEC.md is the source of truth** for the design, formats, assumptions and milestones. Read it before working on anything.

## Environment (Windows, native, no WSL, no CMake)
- **C++:** MSVC 14.52 (VS 18 Build Tools). The build uses the same technique as the user's FlappyBirdC++ project: `vcvars64.bat` + `cl`, driven by `build.bat` and `.vscode/tasks.json`. Third-party code is vendored in `external/`.
- **Always call the script as `.\build.bat`.** The bare name `build.bat` is not found in this shell environment.
  - `.\build.bat release`: builds every `cpp/apps/*.cpp` into `bin/release/<name>.exe`, linked with all `cpp/src/*.cpp`.
  - `.\build.bat debug`: the same in debug, into `bin/debug/`.
  - `.\build.bat test`: builds the doctest suite (`cpp/tests/*.cpp`) into `bin/debug/tests.exe` and runs it.
  - `.\build.bat asan`: the test suite with `/fsanitize=address` (added in M3).
  - `.\build.bat all`: release + test. `.\build.bat clean` removes the build outputs.
  - From PowerShell: `cmd /d /c ".\build.bat all"`.
- **Flags:** `/std:c++20 /W4 /WX /permissive-`. Warnings are errors, and vendored headers are silenced with `/external:I`.
- **Python:** 3.14. **Never use bare `python`**, because it is a Microsoft Store stub. Use `.venv\Scripts\python`. The venv was created from `%LOCALAPPDATA%\Python\bin\python.exe`.
  - Tests: `.venv\Scripts\python -m pytest -q` (config is in `pyproject.toml`; the package lives in `python/mmml`).
  - Dependencies are pinned in `requirements.txt`. Pin any new package there too.
- **Site:** Node 24. `npm --prefix site run dev | build`.
- **LightGBM runs on CPU.** The PyPI wheel has no GPU support. See SPEC §6.2.

## C++ conventions
- The core (`cpp/include/mmsim`, `cpp/src`) uses **only standard C++20**: no `<windows.h>`, no mmap, no OS calls. These are needed for the WASM build. OS-specific code goes in `cpp/apps/`.
- Prices and quantities are integer ticks and lots (`Px`, `Qty`). Never use floating-point prices in the book or the matching logic.
- Hot path (book update, event loop): no heap allocation per event, no exceptions, no virtual dispatch per event, no iostream in loops.
- Every new module gets doctest tests in `cpp/tests/test_<module>.cpp`.
- Namespace `mmsim`, headers `#pragma once`, `snake_case` functions and variables, `PascalCase` types.

## Research rules (non-negotiable)
- No lookahead. Features look backwards only. Labels are built in Python from the future mid. Predictions become visible only after the model latency.
- Walk-forward exactly as in SPEC §7. **A test day is evaluated once, with frozen parameters.** The baseline gets the same tuning budget as the ML variant.
- Seeds are fixed. Every reported run writes a run directory with config, git hash and input hashes (SPEC §9).
- **Never invent or estimate the headline numbers** (`[X]M events/s`, Sharpe X → Y, CIs). Fill them only from a logged run, and cite its run ID.
- When results disappoint, report them honestly. Don't tune on test days to make them look better.
- Changes to features, labels, splits, fills or metrics must be reviewed by the `backtest-auditor` sub-agent.

## Data
- `data/` is gitignored and **never committed** (it holds GBs of raw `.csv.gz` and converted `.evt` files). `results/` is gitignored except `results/summary/`.
- Tardis free samples cover the 1st of each month. Use `GET` (`HEAD` returns 404).

## Sub-agents (`.claude/agents/`)
| Agent | Use for |
|---|---|
| `data-engineer` | Tardis download and conversion, `.evt`/`.sig` formats, data validation |
| `cpp-sim-engineer` | Engine modules, apps, MSVC build, tests, performance |
| `quant-researcher` | Features design, LightGBM, walk-forward, bootstrap, reports |
| `frontend-engineer` | `site/` (F1 from the approved mockup, then M10 with real results), the export contract, canvas replay, Pages deploy, WASM demo (M11) |
| `backtest-auditor` | Read-only review for leakage, lookahead, optimistic fills and statistics errors |

## Token economy (usage is limited)
- **Read narrowly.** Grep, then read only the line ranges you need. Don't re-read SPEC.md in full: read the sections your task names.
- **Keep command output small.** Pipe long output through `| tail -20` or a summary script. Never print data files, full test logs or JSON dumps. Run long jobs (conversion, all-day runs) with only the final summary printed.
- **Don't poll.** Start long jobs once and check the result when they finish. Don't loop on status checks.
- **Terse final reports (≤ 300 words):** files changed, test results, key numbers, decisions, open issues. Put long doc text in the files themselves, not in the report.
- **Stop when the acceptance criteria are met.** No extra polish beyond the milestone.

## Workflow
- Work milestone by milestone (SPEC §12). Tick the checkbox when a milestone's acceptance criteria are met.
- **Documentation:** `README.md` is the front page (links, headline results, quickstart). `docs/PROJECT.md` is the design & evaluation report, and `docs/RESEARCH.md` is the quant research note (keep it consistent when the features, model or hypothesis change). Update the README quickstart and results table when commands or numbers change.
  - Keep `docs/PROJECT.md` a short report for outside readers. Update a section only when its facts change, and cite the run ID for results.
  - Development history belongs in commit messages: individual decisions, audit findings, test lists and timelines. Study details belong in `results/summary/`.
  - Check that the page renders correctly on GitHub after editing.
- **Images in the docs.** Where appropriate, show the product working and the results with images in `docs/images/` (charts, screenshots, replay GIFs).
  - They are generated by scripts from real runs, for example `python/mmml/report.py` and the site screenshots.
  - Each one is captioned with its run ID or command.
  - Synthetic or illustrative images are labelled as such.
  - Keep each file small (ideally under 500 KB).
- **At the completion of each milestone, commit and push to `origin/main`.** Use a commit message like `M<n>: <summary>`. Before committing, run `.\build.bat all` and pytest, and run `npm --prefix site run build` if `site/` changed.
- Don't commit `data/`, `bin/`, `build/`, `.venv/`, `node_modules/` or large result files.
