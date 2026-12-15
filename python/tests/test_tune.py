import numpy as np
import pandas as pd
import pytest

from mmml import tune
from mmml.data.evt import EVENT_DTYPE, write_evt


def rows(nets, fills=500, symbol="BTCUSDT", dates=tune.DEV_DATES):
    """nets: {cell: [net per day]}; fills: int or {cell: [fills per day]}."""
    out = []
    for c, ns in nets.items():
        for i, (d, n) in enumerate(zip(dates, ns)):
            f = fills[c][i] if isinstance(fills, dict) else fills
            out.append(dict(cell=c, symbol=symbol, date=d, extra_bps=1.0, gamma_bp=0.1, requote_bps=0.0, max_age_ms=5000,
                            status="ok", net=n, fills=f, spread_capture=0.0, adverse_1s=0.0, inventory=0.0,
                            maker_fees=0.0, eod_exit=0.0, notional=1e5, minutes=1400.0))
    return pd.DataFrame(out)


@pytest.mark.parametrize("sym,date", [("BTCUSDT", 20250401), ("ETHUSDT", 20251101), ("SOLUSDT", 20241201)])
def test_refuses_non_dev_days(sym, date, tmp_path):
    with pytest.raises(tune.NotADevDay):
        tune.evt_path(tmp_path, sym, date)


def test_refuses_test_day_renamed_to_dev_day(tmp_path):
    write_evt(tmp_path / "BTCUSDT_20241201.evt", np.zeros(1, EVENT_DTYPE), 20250401, "BTCUSDT", 0.1, 0.001)
    with pytest.raises(tune.NotADevDay):
        tune.evt_path(tmp_path, "BTCUSDT", 20241201)


def test_bps_conversion():
    o = tune.Cell(2.0, 0.1, 0.25).overrides(970_000)  # 97 ticks per bp
    assert o["/as/extra_half_spread_ticks"] == pytest.approx(194)
    assert o["/as/gamma"] == pytest.approx(0.1 / 97)
    assert o["/as/requote_ticks"] == pytest.approx(24.25)
    assert tune.Cell(0, 0.1).overrides(970_000)["/as/requote_ticks"] == 1.0
    # The inventory skew gamma * sigma^2 * tau is the same in bp at any price level.
    skew = [tune.Cell(0, 0.1).overrides(m)["/as/gamma"] * (0.35 * m * 1e-4) ** 2 * 10 / (m * 1e-4) for m in (3e5, 1e6)]
    assert skew[0] == pytest.approx(skew[1]) == pytest.approx(0.1 * 0.35**2 * 10)


def test_study_cells_are_unique():
    ids = [c.id for c in tune.study_cells("as1")]
    assert len(ids) == len(set(ids)) == 33


def test_scheduler_respects_memory_and_worker_caps():
    assert tune.pick_next([5, 3], [4], 8, 5) == 1  # the first does not fit, the second does
    assert tune.pick_next([5], [4], 8, 5) is None
    assert tune.pick_next([1], [1, 1], 100, 2) is None
    assert tune.pick_next([50], [], 8, 5) == 0  # too large for the budget: alone
    assert tune.pick_next([], [], 8, 5) is None


def test_resume_skips_finished_and_retries_failed(tmp_path):
    cells, days = [tune.Cell(1, 0.1), tune.Cell(2, 0.1)], [("BTCUSDT", 20241201)]
    key = (cells[0].id, "BTCUSDT", 20241201)
    base = {"cell": key[0], "symbol": key[1], "date": key[2]}
    tune.save_rows(tmp_path / "r.csv", {key: base | {"status": "ok"}})
    got = tune.load_rows(tmp_path / "r.csv")
    assert tune.todo(cells, days, got) == [(cells[1], "BTCUSDT", 20241201)]
    tune.save_rows(tmp_path / "r.csv", {key: base | {"status": "exit3"}})
    assert len(tune.todo(cells, days, tune.load_rows(tmp_path / "r.csv"))) == 2


def test_select_uses_mean_pnl_and_fill_floor_on_every_day():
    df = rows({"a": [10, 10, 10, 10], "b": [90, -20, 5, 5], "c": [50, 50, 50, 50]},
              {"a": [500] * 4, "b": [500] * 4, "c": [500, 500, 500, 99]})
    assert tune.select(df)["cell"] == "b"
    assert tune.select(df, min_fills=99)["cell"] == "c"
    assert tune.select(df, min_fills=1000) is None


def test_select_needs_all_days():
    df = rows({"a": [1, 1, 1, 1], "b": [9, 9, 9, 9]})
    df = df.drop(df[(df["cell"] == "b") & (df["date"] == 20250301)].index)
    assert tune.select(df)["cell"] == "a"


def test_next_day_check_only_uses_the_previous_day():
    df = rows({"a": [5, -1, 0, 7], "b": [1, 3, 9, -8]})
    n = tune.next_day_check(df)
    assert list(n["cell"]) == ["a", "b", "b"]
    assert list(n["net_next"]) == [-1, 9, -8]


def test_grid_parity():
    a = [{"extra_bps": x, "gamma_bp": 0.1} for x in (1, 2, 3, 4)]
    m = [{"extra_bps": x, "gamma_bp": 0.1, "alpha": al} for x in (1, 3) for al in (0, 1)]
    assert tune.check_grid_parity(a, m) == 4
    with pytest.raises(ValueError, match="unequal"):
        tune.check_grid_parity(a[:3], m)
    with pytest.raises(ValueError, match="widen"):
        tune.check_grid_parity(a, [{"extra_bps": 1, "gamma_bp": 0.1, "alpha": x} for x in (0, 1, 2, 3)])
    with pytest.raises(ValueError, match="lacks"):
        tune.check_grid_parity(a, [dict(c, extra_bps=c["extra_bps"] + 9) for c in m])


def test_proposed_grids_have_equal_budgets():
    a, m = tune.proposed_prereg_grids()
    assert len(a) == len(m) == 32 == tune.check_grid_parity(a, m)
    assert {c["extra_bps"] for c in m} < {c["extra_bps"] for c in a}
