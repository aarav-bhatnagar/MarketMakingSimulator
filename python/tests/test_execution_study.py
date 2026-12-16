"""scripts/execution_sim_study.py: budgets, the frozen evaluation, the control and the paired interval."""

import importlib.util
from pathlib import Path

import numpy as np
import pandas as pd
import pytest

_spec = importlib.util.spec_from_file_location("exec_study", Path(__file__).resolve().parents[2] / "scripts" /
                                               "execution_sim_study.py")
st = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(st)


def _parents(cost, sides=None):
    n = len(cost)
    return pd.DataFrame({"parent": range(n), "arrival_ts_us": np.arange(n) * 40_000_000, "side": sides or ["buy"] * n,
                         "qty_lots": 5, "cost_bps": cost, "complete": 1})


def test_every_policy_gets_the_same_number_of_settings():
    q = {x: x for x in (*st.CROSS_Q, *st.WAIT_Q) if x}
    assert len(st.base_grid()) == 12
    for base in st.base_grid():
        for arm in "bcde":
            g = st.own_grid(arm, base, q)
            assert len({str(sorted(x.items())) for x in g}) == 12  # all different
            assert any(all(x.get(k, 0) == base.get(k, 0) for k in ("repeg_bps", "give_up", "stop_bps", "cross_at", "wait_at"))
                       for x in g)  # each can keep the common best setting


def test_tuning_uses_the_tuning_day_only_and_is_frozen(tmp_path, monkeypatch):
    s, seen = st.Study(tmp_path, tmp_path), []

    def fake_run(cell, arm, sym, day, dl, settings, **kw):
        seen.append(day)
        s.done[cell] = {"cost_bp": 3 + settings.get("repeg_bps", 9) / 1e7 + settings.get("stop_bps", 0)}

    monkeypatch.setattr(s, "run", fake_run)
    monkeypatch.setattr(s, "write_shifted", lambda sym, day: seen.append(day))
    monkeypatch.setattr(s, "quantiles", lambda sym, arm: {x: x for x in (*st.CROSS_Q, *st.WAIT_Q) if x})
    sel = s.tune()
    assert set(seen) == {st.TUNE}
    assert len({v["n_settings"] for v in sel.values()}) == 1
    assert sel["b-30-BTCUSDT"]["settings"]["repeg_bps"] == 0
    n = len(seen)
    assert s.tune() == sel and len(seen) == n  # read back from selection.json, nothing is run again


def test_shifted_control_moves_values_by_two_hours():
    v = np.arange(864_000)
    s = st.shifted(v)
    assert s[72_000] == 0 and s[100_000] == 28_000
    assert (np.sort(s) == v).all()


def test_paired_saving_interval_covers_the_true_mean():
    rng, hit = np.random.default_rng(1), 0
    for k in range(200):
        common = rng.normal(0, 5, 1500)
        block = np.repeat(rng.normal(0, 0.5, 100), 15)  # dependence inside a block
        r = st.paired_saving(_parents(common + 0.3 + block + rng.normal(0, 1, 1500)), _parents(common), seed=k, n=500)
        hit += r["lo"] <= 0.3 <= r["hi"]
    assert 0.90 <= hit / 200 <= 0.985
    assert r["n"] == 1500 and r["blocks"] == 100


def test_paired_saving_needs_the_same_parents():
    a = _parents([1.0] * 60)
    with pytest.raises(AssertionError):
        st.paired_saving(a, _parents([1.0] * 60, ["sell"] * 60))
    b = a.copy()
    b.loc[3, "complete"] = 0
    assert st.paired_saving(a, b, n=50)["n"] == 59
