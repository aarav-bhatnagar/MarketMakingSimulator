import json

import numpy as np
import pytest

from mmml.ml.featio import CONTRACT_COLUMNS, load_day
from mmml.ml.labels import day_labels, forward_log_return, parse_horizon
from mmml.ml.synthetic import make_day, write_day

G = 100_000  # 100 ms grid in us


def test_hand_built_series_with_end_of_day_valid_and_warmup_drops():
    ts = np.arange(10, dtype=np.int64) * G + 1_000_000
    mid = np.array([100, 101, 102, 103, 104, 105, 106, 107, 108, 109], float)
    valid = np.ones(10)
    valid[2] = 0  # invalid at t
    valid[7] = 0  # invalid at t+h for t=4, and at t for t=7
    lab = forward_log_return(ts, mid, valid, 3 * G, warmup_end_ts_us=int(ts[1]))
    # t=0 warm-up; t=2,7 invalid at t; t=4 -> t+h=7 invalid; t=7,8,9 cross the end of day
    assert lab.rows.tolist() == [1, 3, 5, 6]
    assert lab.target_rows.tolist() == [4, 6, 8, 9]
    np.testing.assert_allclose(lab.y, np.log(mid[[4, 6, 8, 9]] / mid[[1, 3, 5, 6]]), rtol=0, atol=1e-15)


def test_labels_whose_window_touches_a_gap_are_dropped():
    ts = np.arange(20, dtype=np.int64) * G
    gap = np.array([[ts[10] + 1, ts[12]]])  # closed gap [10.0x, 12]; window (T, T+h] with h=3G
    lab = forward_log_return(ts, np.full(20, 5.0), np.ones(20), 3 * G, 0, gap)
    # (T, T+3G] hits [s, e] iff s <= T+3G and e > T  ->  T in {8, 9, 10, 11} dropped; T=7 ends at 10 < s
    assert lab.rows.tolist() == [0, 1, 2, 3, 4, 5, 6, 7, 12, 13, 14, 15, 16]
    # a gap ending exactly at T does not drop T (state at T is after the snapshot)
    lab2 = forward_log_return(ts, np.full(20, 5.0), np.ones(20), G, 0, np.array([[ts[3], ts[5]]]))
    assert 5 in lab2.rows.tolist() and 4 not in lab2.rows.tolist() and 2 not in lab2.rows.tolist()
    assert 1 in lab2.rows.tolist()


def test_day_labels_use_sidecar_gaps_and_tradable_return(tmp_path):
    arr, meta = make_day("BTCUSDT", 20250101, n_rows=500, warmup_rows=0, invalid_frac=0, gaps_rows=((200, 230),))
    d = load_day(write_day(tmp_path, arr, meta))
    lab = day_labels(d, 1_000_000)  # 10 rows
    assert not np.any((lab.rows >= 190) & (lab.rows < 230))
    assert 189 in lab.rows and 230 in lab.rows
    from mmml.ml.labels import tradable_return
    mid = d.col("mid")
    yt0 = tradable_return(d, lab, 0)
    np.testing.assert_array_equal(yt0, lab.y)
    yt = tradable_return(d, lab, 1000)  # 1 ms -> start at the next grid row (rounded up)
    np.testing.assert_allclose(yt, np.log(mid[lab.target_rows]) - np.log(mid[lab.rows + 1]), atol=1e-15)


# The keys of a real featdump sidecar (featdump_version 1, BTCUSDT 2025-02-01); the numbers are made up.
REAL_SIDECAR = {
    "symbol": "BTCUSDT", "date": 20250201, "tick_size": 0.1, "lot_size": 0.001, "grid_ms": 100, "n_samples": 500,
    "columns": list(CONTRACT_COLUMNS), "warmup_end_ts_us": 1738368000000000, "featdump_version": 1, "notes": "...",
    "rv_half_life_s": 30.0, "engine_version": "0.0.1", "input": "x.evt", "n_events": 9, "n_valid": 490,
    "first_book_ts_us": 1738368000000000, "snapshot_blocks": 2,
    "snapshot_block_ts_us": [1738368000000000, 1738368020900000],
    "gaps_us": [[1738368020007481, 1738368021089555]], "gap_total_s": 1.082074,
    "reset_refill_end_ts_us": [1738368051000000], "rows_masked_by_gap": 10, "window_resets": 2,
    "dup_snapshot_blocks": 0, "dup_snapshot_rows": 0, "trades_skipped_pre_book": 0, "ofi_updates": 9,
    "bucket_gap_resets": 0, "compute_s": 1.0, "write_s": 0.1}


def test_gaps_are_read_from_a_real_sidecar(tmp_path):
    arr, _ = make_day("BTCUSDT", 20250201, n_rows=500, warmup_rows=0, invalid_frac=0)  # every row valid
    d = load_day(write_day(tmp_path, arr, REAL_SIDECAR))
    assert d.gaps.tolist() == REAL_SIDECAR["gaps_us"]
    rows = day_labels(d, 1_000_000).rows.tolist()
    # The gap lies in (200, 211). (T, T+10] touches it for T = 191..210.
    assert rows == [*range(191), *range(211, 490)]
    for key in ("gaps", None):  # an old or damaged sidecar must not pass as "no gaps"
        meta = {k: v for k, v in REAL_SIDECAR.items() if k != "gaps_us"}
        p = write_day(tmp_path / str(key), arr, meta | ({key: REAL_SIDECAR["gaps_us"]} if key else {}))
        with pytest.raises(ValueError, match="gaps_us"):
            load_day(p)


def test_last_labelled_row_is_exactly_h_before_day_end():
    ts = np.arange(50, dtype=np.int64) * G
    lab = forward_log_return(ts, np.full(50, 7.0), np.ones(50), 10 * G, 0)
    assert lab.rows.max() == 39 and lab.target_rows.max() == 49
    assert np.all(lab.y == 0)


def test_grid_gap_and_bad_mid_are_dropped():
    ts = np.array([0, 1, 2, 4, 5, 6], np.int64) * G  # row for t=3 missing
    mid = np.array([1.0, 2.0, np.nan, 4.0, 5.0, 6.0])
    lab = forward_log_return(ts, mid, np.ones(6), G, 0)
    # t=0 -> 1 ok; t=1 -> 2 has NaN mid; t=2 NaN; t=4(row3)->5 ok; t=5 -> 6 ok; t=6 end
    assert lab.rows.tolist() == [0, 3, 4]


def test_label_uses_only_mid_at_t_and_t_plus_h():
    ts = np.arange(30, dtype=np.int64) * G
    rng = np.random.default_rng(1)
    mid = 100 + rng.random(30)
    base = forward_log_return(ts, mid, np.ones(30), 5 * G, 0)
    # changing mid at row 12 changes only the labels at t=12 and t=7
    mid2 = mid.copy()
    mid2[12] *= 1.5
    lab2 = forward_log_return(ts, mid2, np.ones(30), 5 * G, 0)
    changed = base.rows[base.y != lab2.y]
    assert sorted(changed.tolist()) == [7, 12]


def test_day_labels_reads_columns_by_name_and_ignores_other_columns(tmp_path):
    arr, meta = make_day("BTCUSDT", 20250101, n_rows=400, warmup_rows=20)
    p = write_day(tmp_path / "a", arr, meta)
    # permute the column order (contract: read by name, never by position) and scramble features
    perm = list(reversed(range(len(CONTRACT_COLUMNS))))
    arr2 = arr[:, perm].copy()
    meta2 = dict(meta, columns=[CONTRACT_COLUMNS[j] for j in perm])
    for j, c in enumerate(meta2["columns"]):
        if c not in ("ts_us", "mid", "valid"):
            arr2[:, j] = np.random.default_rng(j).standard_normal(len(arr2))
    p2 = write_day(tmp_path / "b", arr2, meta2)
    a, b = day_labels(load_day(p), 1_000_000), day_labels(load_day(p2), 1_000_000)
    assert np.array_equal(a.rows, b.rows) and np.array_equal(a.y, b.y)
    d = load_day(p)
    assert a.rows.min() >= 20 and np.all(d.ts_us[a.rows] >= meta["warmup_end_ts_us"])
    assert np.all(d.col("valid")[a.rows] == 1) and np.all(d.col("valid")[a.target_rows] == 1)


def test_horizon_parsing_and_grid_multiple(tmp_path):
    assert parse_horizon("1s") == 1_000_000 and parse_horizon("5s") == 5_000_000
    assert parse_horizon("500ms") == 500_000 and parse_horizon(250) == 250
    with pytest.raises(ValueError):
        parse_horizon("1h")
    arr, meta = make_day("BTCUSDT", 20250101, n_rows=50, warmup_rows=0)
    d = load_day(write_day(tmp_path, arr, meta))
    with pytest.raises(ValueError, match="multiple"):
        day_labels(d, 150_000)


def test_sidecar_mismatch_rejected(tmp_path):
    arr, meta = make_day("BTCUSDT", 20250101, n_rows=50, warmup_rows=0)
    p = write_day(tmp_path, arr, meta)
    p.with_suffix(".json").write_text(json.dumps(dict(meta, n_samples=49)))
    with pytest.raises(ValueError, match="n_samples"):
        load_day(p)
