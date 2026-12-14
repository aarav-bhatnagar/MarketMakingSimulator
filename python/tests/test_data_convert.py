import gzip
import json

import numpy as np
import pytest

from mmml.data import convert as cv
from mmml.data.evt import FLAG_BATCH_LAST, FLAG_SNAPSHOT, TYPE_BOOK, TYPE_TRADE, read_evt
from mmml.data.summary import summarize

SYM = "BTCUSDT"
DATE = "2025-06-01"
BOOK_HDR = "exchange,symbol,timestamp,local_timestamp,is_snapshot,side,price,amount"
TRADE_HDR = "exchange,symbol,timestamp,local_timestamp,id,side,price,amount"


def _write(path, header, rows):
    path.parent.mkdir(parents=True, exist_ok=True)
    with gzip.open(path, "wt", newline="") as f:
        f.write(header + "\n")
        for r in rows:
            f.write(",".join(str(x) for x in r) + "\n")


def make_day(tmp_path, book_rows, trade_rows, sym=SYM, date=DATE):
    raw = tmp_path / "raw"
    bp, tp = cv.raw_paths(raw, sym, date)
    _write(bp, BOOK_HDR, [("binance-futures", sym, *r) for r in book_rows])
    _write(tp, TRADE_HDR, [("binance-futures", sym, *r) for r in trade_rows])
    return raw


def run(tmp_path, book_rows, trade_rows, **kw):
    raw = make_day(tmp_path, book_rows, trade_rows)
    out = tmp_path / "bin"
    st = cv.convert_day(SYM, DATE, raw_dir=raw, out_dir=out, tick=0.1, lot=0.001, force=True, **kw)
    hdr, ev = read_evt(cv.evt_path(out, SYM, DATE), mmap=False)
    return st, hdr, ev


# book rows: (exch_ts, local_ts, is_snapshot, side, price, amount)
# trade rows: (exch_ts, local_ts, id, side, price, amount)
BOOK = [
    (90, 100, "true", "bid", "100.0", "1.0"),
    (90, 100, "true", "ask", "100.1", "2.0"),
    (95, 110, "false", "bid", "100.0", "0"),        # level delete
    (96, 110, "false", "bid", "99.9", "0.5"),
    (97, 120, "true", "bid", "99.8", "1.5"),        # new snapshot block (reset)
    (97, 120, "true", "ask", "99.9", "0.25"),
    (98, 130, "false", "ask", "99.9", "0.001"),
]
TRADES = [
    (80, 105, 1, "buy", "100.1", "0.003"),
    (99, 110, 2, "sell", "100.0", "0.010"),         # ties with two book rows at 110
    (99, 110, 3, "sell", "99.9", "0.020"),
    (100, 140, 4, "buy", "99.9", "1"),
]


def test_tie_ordering_book_before_trade_and_file_order(tmp_path):
    _, hdr, ev = run(tmp_path, BOOK, TRADES)
    assert hdr.n_events == len(BOOK) + len(TRADES)
    got = list(zip(ev["local_ts_us"].tolist(), ev["type"].tolist(), ev["price_ticks"].tolist(),
                   ev["qty_lots"].tolist()))
    assert got == [
        (100, TYPE_BOOK, 1000, 1000), (100, TYPE_BOOK, 1001, 2000),
        (105, TYPE_TRADE, 1001, 3),
        (110, TYPE_BOOK, 1000, 0), (110, TYPE_BOOK, 999, 500),
        (110, TYPE_TRADE, 1000, 10), (110, TYPE_TRADE, 999, 20),
        (120, TYPE_BOOK, 998, 1500), (120, TYPE_BOOK, 999, 250),
        (130, TYPE_BOOK, 999, 1),
        (140, TYPE_TRADE, 999, 1000),
    ]
    assert (np.diff(ev["local_ts_us"]) >= 0).all()
    assert ev["exch_ts_us"][2] == 80


def test_tie_order_stable_for_many_equal_timestamps(tmp_path):
    # 500 book rows at one local_ts must keep file order (prices encode the file position)
    book = [(1, 5, "true", "bid", f"{1 + i * 0.1:.1f}", "1") for i in range(500)]
    _, _, ev = run(tmp_path, book, [(1, 5, 1, "buy", "1.0", "1")])
    assert ev["price_ticks"][:500].tolist() == list(range(10, 510))
    assert ev["type"][-1] == TYPE_TRADE


def test_sides_and_amount_zero(tmp_path):
    _, _, ev = run(tmp_path, BOOK, TRADES)
    assert ev["side"].tolist() == [0, 1, 0, 0, 0, 1, 1, 0, 1, 1, 0]
    assert ev["qty_lots"][3] == 0 and ev["type"][3] == TYPE_BOOK  # amount 0 -> qty 0 (level delete) kept
    assert (ev["reserved"] == 0).all()


def test_snapshot_flags_and_reset_blocks(tmp_path):
    st, _, ev = run(tmp_path, BOOK, TRADES)
    snap = (ev["flags"] & FLAG_SNAPSHOT) != 0
    assert snap.tolist() == [True, True, False, False, False, False, False, True, True, False, False]
    assert not snap[ev["type"] == TYPE_TRADE].any()
    assert st["book"]["snapshot_rows"] == 4
    assert st["book"]["snapshot_blocks"] == 2


def test_batch_last_flag(tmp_path):
    _, _, ev = run(tmp_path, BOOK, TRADES)
    last = ((ev["flags"] & FLAG_BATCH_LAST) != 0).tolist()
    assert last == [False, True, True, False, True, False, True, False, True, True, True]


def test_unsorted_source_is_sorted_and_counted(tmp_path):
    book = [(1, 30, "true", "bid", "1.0", "1"), (1, 10, "false", "bid", "1.0", "2"),
            (1, 20, "false", "bid", "1.0", "3")]
    st, _, ev = run(tmp_path, book, [(1, 15, 1, "buy", "1.0", "1")])
    assert ev["local_ts_us"].tolist() == [10, 15, 20, 30]
    assert ev["qty_lots"].tolist() == [2000, 1000, 3000, 1000]
    assert st["book"]["local_inversions"] == 1
    assert st["book"]["max_local_backstep_us"] == 20
    assert st["trades"]["local_inversions"] == 0


def test_latency_and_grid_stats(tmp_path):
    st, _, _ = run(tmp_path, BOOK, TRADES)
    assert st["book"]["latency_min_us"] == 10 and st["book"]["latency_max_us"] == 32
    assert st["trades"]["latency_min_us"] == 11 and st["trades"]["latency_max_us"] == 40
    assert st["book"]["latency_negative_rows"] == 0
    assert st["book"]["price_tick_gcd"] == 1 and st["book"]["qty_lot_gcd"] == 1
    assert json.loads(cv.stats_path(cv.evt_path(tmp_path / "bin", SYM, DATE)).read_text())["n_events"] == 11


@pytest.mark.parametrize("bad_book, bad_trade, match", [
    ((1, 2, "false", "bid", "100.05", "1"), None, "price 100.05 is not a multiple of 0.1"),
    ((1, 2, "false", "bid", "100.0", "0.0005"), None, "amount 0.0005 is not a multiple of 0.001"),
    (None, (1, 2, 9, "buy", "100.0", "1.0001"), "amount 1.0001 is not a multiple"),
    ((1, 2, "false", "middle", "100.0", "1"), None, "unknown side"),
    (None, (1, 2, 9, "bid", "100.0", "1"), "unknown side"),
    ((-1, 2, "false", "bid", "100.0", "1"), None, "negative timestamp"),
    ((1, -2, "false", "bid", "100.0", "1"), None, "negative local_timestamp"),
    ((1, 2, "false", "bid", "100.0", "-1"), None, "negative amount"),
    ((1, 2, "false", "bid", "0", "1"), None, "non-positive price"),
    (None, (1, 2, 9, "buy", "100.0", "0"), "zero trade amount"),
    ((1, 2, "false", "bid", "", "1"), None, "empty/unparseable"),
])
def test_malformed_rows_raise(tmp_path, bad_book, bad_trade, match):
    book = [(1, 1, "true", "bid", "100.0", "1")] + ([bad_book] if bad_book else [])
    trades = [(1, 1, 1, "buy", "100.0", "1")] + ([bad_trade] if bad_trade else [])
    with pytest.raises(cv.MalformedDataError, match=match):
        run(tmp_path, book, trades)
    assert not cv.evt_path(tmp_path / "bin", SYM, DATE).exists()


def test_tick_error_reports_line_number(tmp_path):
    book = [(1, 1, "true", "bid", "100.0", "1")] * 3 + [(1, 1, "false", "bid", "100.03", "1")]
    with pytest.raises(cv.MalformedDataError, match=r"line 5: price 100.03"):
        run(tmp_path, book, [(1, 1, 1, "buy", "100.0", "1")])


def test_wrong_symbol_raises(tmp_path):
    raw = tmp_path / "raw"
    bp, tp = cv.raw_paths(raw, SYM, DATE)
    _write(bp, BOOK_HDR, [("binance-futures", "ETHUSDT", 1, 1, "true", "bid", "1.0", "1")])
    _write(tp, TRADE_HDR, [("binance-futures", SYM, 1, 1, 1, "buy", "1.0", "1")])
    with pytest.raises(cv.MalformedDataError, match="unexpected symbol"):
        cv.convert_day(SYM, DATE, raw_dir=raw, out_dir=tmp_path / "bin", tick=0.1, lot=0.001)


def test_chunked_reading_matches_single_chunk(tmp_path):
    rng = np.random.default_rng(0)
    n = 3000
    loc = np.sort(rng.integers(10, 500, n))
    book = [(int(t) - 3, int(t), "true" if i < 10 else "false", "bid" if rng.random() < .5 else "ask",
             f"{rng.integers(900, 1100) / 10:.1f}", f"{rng.integers(0, 5000) / 1000:.3f}") for i, t in enumerate(loc)]
    trades = [(int(t) - 2, int(t), i, "buy", "100.0", "0.001") for i, t in enumerate(np.sort(rng.integers(10, 500, 300)))]
    _, _, ev_big = run(tmp_path / "a", book, trades)
    st, _, ev_small = run(tmp_path / "b", book, trades, block_size=4096)  # forces many chunks
    assert ev_big.tobytes() == ev_small.tobytes()
    assert st["book"]["snapshot_blocks"] == 1 and st["book"]["local_inversions"] == 0


def test_skip_when_up_to_date(tmp_path):
    raw = make_day(tmp_path, BOOK, TRADES)
    out = tmp_path / "bin"
    st1 = cv.convert_day(SYM, DATE, raw_dir=raw, out_dir=out, tick=0.1, lot=0.001)
    assert not st1.get("skipped")
    st2 = cv.convert_day(SYM, DATE, raw_dir=raw, out_dir=out, tick=0.1, lot=0.001)
    assert st2["skipped"] and st2["n_events"] == st1["n_events"]
    st3 = cv.convert_day(SYM, DATE, raw_dir=raw, out_dir=out, tick=0.1, lot=0.001, force=True)
    assert not st3.get("skipped")
    make_day(tmp_path, BOOK[:3], TRADES)  # changed input -> reconverted without --force
    st4 = cv.convert_day(SYM, DATE, raw_dir=raw, out_dir=out, tick=0.1, lot=0.001)
    assert not st4.get("skipped") and st4["n_events"] == 3 + len(TRADES)


def test_summary_table(tmp_path):
    run(tmp_path, BOOK, TRADES)
    rows = summarize(tmp_path / "bin", tmp_path / "summary")
    assert len(rows) == 1
    r = rows[0]
    assert (r["n_events"], r["n_book"], r["n_trades"], r["n_snapshot_rows"], r["snapshot_blocks"]) == (11, 7, 4, 4, 2)
    assert r["n_batches"] == 7
    md = (tmp_path / "summary" / "data_summary.md").read_text(encoding="utf-8")
    assert "| BTCUSDT | 2025-06-01 | 11 |" in md
    assert (tmp_path / "summary" / "data_summary.csv").read_text().startswith("symbol,date,n_events")


def test_blockwise_batch_last_matches_naive(tmp_path, monkeypatch):
    rng = np.random.default_rng(1)
    book = [(1, int(t), "false", "bid", "1.0", "1") for t in np.sort(rng.integers(1, 40, 400))]
    trades = [(1, int(t), i, "buy", "1.0", "1") for i, t in enumerate(np.sort(rng.integers(1, 40, 100)))]
    monkeypatch.setattr(cv, "WRITE_BLOCK", 7)  # many blocks, boundaries inside batches
    _, _, ev = run(tmp_path, book, trades)
    ts, ty = ev["local_ts_us"], ev["type"]
    naive = np.append((ts[1:] != ts[:-1]) | (ty[1:] != ty[:-1]), True)
    assert (((ev["flags"] & FLAG_BATCH_LAST) != 0) == naive).all()
    assert (np.diff(ts) >= 0).all()


def test_scattered_source_uses_mmap_fallback_and_matches(tmp_path, monkeypatch):
    rng = np.random.default_rng(2)
    ts = rng.permutation(np.repeat(np.arange(10, 210), 3))  # heavily unsorted source, ties of 3
    book = [(1, int(t), "false", "bid" if i % 2 else "ask", f"{(100 + i) / 10:.1f}", "1") for i, t in enumerate(ts)]
    trades = [(1, int(t), i, "sell", "1.0", "0.002") for i, t in enumerate(range(10, 210, 7))]
    _, _, ref = run(tmp_path / "a", book, trades)
    monkeypatch.setattr(cv, "GATHER_SLACK", 0)
    monkeypatch.setattr(cv, "WRITE_BLOCK", 16)
    st, _, ev = run(tmp_path / "b", book, trades)
    assert st["gather"]["mmap_reads"] > 0
    assert ev.tobytes() == ref.tobytes()
    # stable: equal local_ts keep file order (prices increase with file position)
    b = ev[ev["type"] == TYPE_BOOK]
    for t in np.unique(b["local_ts_us"]):
        assert (np.diff(b["price_ticks"][b["local_ts_us"] == t]) > 0).all()
    assert st["book"]["local_inversions"] > 0
