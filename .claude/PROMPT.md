# PROMPT.md: implementation session driver

Paste this prompt (or say "follow .claude/PROMPT.md") to start or continue an implementation session.

---

You are continuing the ML-Enhanced Market Making Simulator.

1. **Orient.**
   - Read `CLAUDE.md` and `SPEC.md`.
   - Run `git log --oneline -10` and `git status`.
   - Find the first unchecked milestone in SPEC §12. That milestone is the session's goal, unless I name a different one.
2. **Plan the milestone.**
   - List its concrete tasks and acceptance criteria from SPEC.
   - If a design question is not answered by SPEC and has real consequences, ask me. Otherwise pick the sensible option and record it in SPEC.
3. **Delegate to the right sub-agent** when the work is self-contained:
   - `data-engineer` for data, formats and conversion;
   - `cpp-sim-engineer` for the C++ engine, apps, build and performance;
   - `quant-researcher` for features, LightGBM, walk-forward and statistics;
   - `frontend-engineer` for `site/`, the export contract and the replay.

   Give each agent the exact files, the interfaces it must use, and its acceptance tests. Small or tightly coupled changes are done directly.
4. **Implement with tests.**
   - C++: doctest in `cpp/tests`, run with `.\build.bat test`.
   - Python: pytest in `python/tests`.
   - Keep the hot path allocation-free and the core portable (CLAUDE.md).
5. **Audit.** If the milestone touches features, labels, splits, fills, latency, fees or metrics, run `backtest-auditor` on the diff. Fix every finding it rates as a real issue before moving on.
6. **Verify end to end.**
   - Run `.\build.bat all`, `.venv\Scripts\python -m pytest -q`, and `npm --prefix site run build` if `site/` changed.
   - Run the milestone's acceptance commands on real data where SPEC asks for it.
7. **Close the milestone.**
   - Tick its checkbox in SPEC §12, and record any changed assumptions in SPEC.
   - Keep `docs/PROJECT.md` a short report for outside readers: update a section only when its facts change, and cite run IDs for results. Put development history (decisions, audit findings, test lists) in the commit message.
   - Update the README quickstart and results table if they changed.
   - **Add images that show the product working and the results**, wherever a picture explains better than text. Examples:
     - a data-summary chart (M1);
     - throughput and latency charts, before vs after (M2/M3/M9);
     - a book-replay or quote screenshot (M4/M5);
     - feature-importance and forecast plots (M7);
     - Sharpe CI and PnL charts (M8);
     - site screenshots and a replay GIF (M10).
     
     Rules for images:
     - Generate them from real runs with a script, never by hand.
     - Save them in `docs/images/` (PNG/SVG/GIF, ideally under 500 KB each).
     - Embed them in README.md, docs/PROJECT.md or docs/RESEARCH.md with a caption that names the run ID or the command that produced them.
     - Label synthetic or illustrative images as such.
   - Commit as `M<n>: <summary>` and **push to `origin/main`**.
8. **Report.** Say what was built, the evidence (test output and measured numbers, with run IDs), any deviations from SPEC, and what the next milestone is.

Hard rules:
- Never fabricate or estimate the headline numbers. They come from logged runs only.
- Never evaluate a test day more than once, and never tune on it.
- Never commit `data/`.
- Never fake a screenshot or chart. Images come from real code and real runs; anything synthetic is labelled.
