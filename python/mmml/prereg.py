"""The frozen pre-registration (SPEC 7.1): grid rules and loading.

``check_grid_parity`` makes the same checks as ``check_grids`` in cpp/apps/day_guard.hpp; both
test suites read cpp/tests/fixtures/prereg_grids.json. A grid point holds the five tuned fields
of mmsim's ``as`` block, and each of the first three in exactly one of its two units.
"""

from __future__ import annotations

import json
from pathlib import Path

# (ticks, basis points)
UNIT_PAIRS = (("gamma", "gamma_bp"), ("requote_ticks", "requote_bps"),
              ("extra_half_spread_ticks", "extra_half_spread_bps"))
WIDTHS = UNIT_PAIRS[2]


def _key(p: dict) -> tuple:
    return tuple(sorted(p.items()))


def _check_point(arm: str, p: dict) -> None:
    if not isinstance(p, dict) or len(p) != 5:
        raise ValueError(f"grids: {arm} point {p} must hold the five tuned fields")
    for pair in (*UNIT_PAIRS, ("alpha",), ("beta",)):
        if sum(f in p for f in pair) != 1:
            raise ValueError(f"grids: {arm} point {p} must give {pair[0]} in exactly one form")
    if any(isinstance(v, bool) or not isinstance(v, (int, float)) for v in p.values()):
        raise ValueError(f"grids: {arm} point {p} has a value that is not a number")


def check_grid_parity(as_grid: list[dict], ml_grid: list[dict]) -> int:
    """Both arms get the same number of distinct configurations in one unit, both can widen,
    and every ML configuration with alpha = beta = 0 is also an AS configuration. Returns the
    count."""
    for arm, g in (("as", as_grid), ("as_ml", ml_grid)):
        if not isinstance(g, list) or not g:
            raise ValueError(f"grids: {arm} must be a non-empty list of points")
        for p in g:
            _check_point(arm, p)
            if set(p) != set(as_grid[0]):
                raise ValueError("grids: the points mix ticks and basis points")
        if len({_key(p) for p in g}) != len(g):
            raise ValueError(f"grids: {arm} has duplicates")
        if len({p[w] for p in g for w in WIDTHS if w in p}) < 2:
            raise ValueError(f"grids: {arm} cannot widen its quotes")
    if any(p["alpha"] or p["beta"] for p in as_grid):
        raise ValueError("grids: as uses the signal")
    as_keys = {_key(p) for p in as_grid}
    for p in ml_grid:
        if not p["alpha"] and not p["beta"] and _key(p) not in as_keys:
            raise ValueError(f"grids: as lacks the as_ml point {p}")
    if len(as_grid) != len(ml_grid):
        raise ValueError(f"grids: unequal tuning budget: as {len(as_grid)}, as_ml {len(ml_grid)}")
    return len(as_grid)


def check_grids(grids: dict) -> int:
    if not isinstance(grids, dict) or set(grids) != {"as", "as_ml"}:
        raise ValueError("grids: need exactly the lists as and as_ml")
    return check_grid_parity(grids["as"], grids["as_ml"])


def load_prereg(path: Path) -> dict:
    """The pre-registration, refused unless it is frozen and its grids are valid. mmsim checks
    the remaining fields against each run."""
    pre = json.loads(Path(path).read_text(encoding="utf-8"))
    if not isinstance(pre, dict) or pre.get("schema") != "mmsim-prereg-1" or pre.get("frozen") is not True:
        raise ValueError(f"{path}: not a frozen mmsim-prereg-1 file")
    check_grids(pre.get("grids"))
    for name, ab in pre.get("ablations", {}).items():
        if "grids" in ab:
            if ab.get("selection", "primary") == "primary":
                raise ValueError(f"{path}: ablation {name} has its own grids, so it needs its own selection")
            check_grids(ab["grids"])
    return pre
