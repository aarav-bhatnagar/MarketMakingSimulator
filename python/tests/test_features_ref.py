import json
import subprocess
from pathlib import Path

import numpy as np
import pytest

from mmml.data.evt import EVENT_DTYPE, FLAG_BATCH_LAST, FLAG_SNAPSHOT, write_evt
from mmml.features_ref import COLUMNS, C, compare, compute_features_ref

ROOT = Path(__file__).resolve().parents[2]
FEATDUMP = ROOT / "bin" / "release" / "featdump.exe"
DAY = 1_733_011_200_000_000  # 2024-12-01T00:00:00Z


def _rows(spec):
    ev = np.zeros(len(spec), EVENT_DTYPE)
    for i, (ts, typ, side, px, q, fl) in enumerate(spec):
        ev[i] = (ts, ts, q, px, typ, side, fl, 0)
    return ev


def synthetic_events(seed=3, n_batches=30_000, resets=(9_000, 21_000)):
    """Random-walk L2 book + trades, with an opening snapshot and mid-day resets after gaps."""
    rng = np.random.default_rng(seed)
    out = []
    ts = DAY + 700_000
    mid = 100_000
    out.append((DAY + 100_000, 1, 0, mid, 5, FLAG_BATCH_LAST))  # trade before the book (skipped)

    def snap(ts, mid):
        rows = [(ts, 0, 0, mid - 1 - i, int(rng.integers(1, 50)), FLAG_SNAPSHOT) for i in range(40)]
        rows += [(ts, 0, 1, mid + 1 + i, int(rng.integers(1, 50)), FLAG_SNAPSHOT) for i in range(40)]
        rows[-1] = rows[-1][:5] + (FLAG_SNAPSHOT | FLAG_BATCH_LAST,)
        return rows

    out += snap(ts, mid)
    book = {0: {mid - 1 - i: 1 for i in range(40)}, 1: {mid + 1 + i: 1 for i in range(40)}}
    for k in range(n_batches):
        ts += int(rng.integers(1, 60_000))
        if k in resets:
            ts += 1_500_000  # reconnect gap
            mid += int(rng.integers(-20, 21))
            out += snap(ts, mid)
            book = {0: {mid - 1 - i: 1 for i in range(40)}, 1: {mid + 1 + i: 1 for i in range(40)}}
            continue
        if rng.random() < 0.25:
            m = int(rng.integers(1, 4))
            for j in range(m):
                side = int(rng.integers(0, 2))
                px = max(book[0]) if side else min(book[1])
                out.append((ts, 1, side, px, int(rng.integers(1, 30)), FLAG_BATCH_LAST if j == m - 1 else 0))
            continue
        mid += int(rng.integers(-1, 2))
        m = int(rng.integers(1, 5))
        for j in range(m):
            side = int(rng.integers(0, 2))
            off = int(rng.geometric(0.3))
            px = mid - off if side == 0 else mid + off
            if side == 0 and book[1] and px >= min(book[1]):
                px = min(book[1]) - 1
            if side == 1 and book[0] and px <= max(book[0]):
                px = max(book[0]) + 1
            q = 0 if (px in book[side] and rng.random() < 0.3 and len(book[side]) > 3) else int(rng.integers(1, 80))
            if q:
                book[side][px] = q
            else:
                book[side].pop(px, None)
            out.append((ts, 0, side, px, q, FLAG_BATCH_LAST if j == m - 1 else 0))
    return _rows([(t, ty, s, p, q, f) for (t, ty, s, p, q, f) in out])


def test_reference_hand_built():
    B, T = 0, 1
    ev = _rows([
        (DAY + 1_000, B, 0, 100, 10, FLAG_SNAPSHOT),
        (DAY + 1_000, B, 1, 101, 10, FLAG_SNAPSHOT | FLAG_BATCH_LAST),
        (DAY + 50_000, B, 0, 100, 14, FLAG_BATCH_LAST),   # OFI +4, depth 24
        (DAY + 60_000, T, 0, 101, 3, FLAG_BATCH_LAST),
        (DAY + 100_000, T, 1, 100, 1, FLAG_BATCH_LAST),   # exactly on the grid: included
        (DAY + 100_001, B, 1, 101, 99, FLAG_BATCH_LAST),  # 1 us later: next row
        (DAY + 200_000, B, 0, 99, 1, FLAG_BATCH_LAST),
    ])
    rows, gaps = compute_features_ref(ev, tick_size=0.1)
    assert gaps == []
    assert rows.shape == (2, len(COLUMNS))
    r = rows[0]
    assert r[C["ts_us"]] == DAY + 100_000 and r[C["valid"]] == 1.0
    assert r[C["mid"]] == pytest.approx(10.05)
    assert r[C["obi_1"]] == pytest.approx(4 / 24)
    assert r[C["ofi_100ms"]] == pytest.approx(2 * 1 * 4 / 24)
    assert r[C["tfi_1s"]] == pytest.approx(2 / 4)
    assert r[C["trade_count_1s"]] == 2 and r[C["trade_vol_1s"]] == 4
    assert rows[1][C["obi_1"]] == pytest.approx((14 - 99) / 113)


def test_reference_gap_mask_and_resets():
    ev = synthetic_events(n_batches=3_000, resets=(1_000,))
    rows, gaps = compute_features_ref(ev, tick_size=0.1)
    assert len(gaps) == 1 and gaps[0][1] - gaps[0][0] >= 1_500_000
    t = rows[:, C["ts_us"]]
    inside = (t > gaps[0][0]) & (t < gaps[0][1])
    assert inside.sum() >= 14 and (rows[inside, C["valid"]] == 0).all()
    after = np.nonzero(t >= gaps[0][1])[0][0]
    assert np.isnan(rows[after, C["ret_1s"]])           # returns never cross a reset
    assert rows[after, C["trade_count_5s"]] <= 3        # trade windows restarted


@pytest.mark.skipif(not FEATDUMP.exists(), reason="build featdump first: .\\build.bat release")
def test_featdump_matches_reference(tmp_path):
    ev = synthetic_events()
    evt = tmp_path / "SYN_20241201.evt"
    write_evt(evt, ev, 20241201, "SYNUSDT", 0.1, 0.001)
    prefix = tmp_path / "out" / "SYN_20241201"
    subprocess.run([str(FEATDUMP), str(evt), str(prefix), "--quiet"], check=True)
    fd = np.load(str(prefix) + ".npy")
    meta = json.loads(Path(str(prefix) + ".json").read_text())
    assert meta["columns"] == COLUMNS
    assert meta["n_samples"] == fd.shape[0] and fd.shape[1] == len(COLUMNS)
    assert fd.dtype == np.float64 and fd.flags["C_CONTIGUOUS"]
    assert meta["date"] == 20241201 and meta["grid_ms"] == 100
    ref, gaps = compute_features_ref(ev, 0.1)
    assert [tuple(g) for g in meta["gaps_us"]] == gaps and len(gaps) == 2
    res = compare(fd, ref)
    bad = {k: v for k, v in res.items() if v["n_bad"] or v["nan_mismatch"]}
    assert not bad, bad
    # everything except the transcendental columns is bit-exact
    for k in COLUMNS:
        if k not in ("rv_ewma", "ret_1s", "ret_5s", "ret_30s", "tod_sin", "tod_cos"):
            assert res[k]["n_exact"] == res[k]["n"], k
    assert (fd[:, C["valid"]] == 1).sum() > 0.9 * len(fd)
