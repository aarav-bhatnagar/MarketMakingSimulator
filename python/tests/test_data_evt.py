import numpy as np
import pytest

from mmml.data.evt import (EVENT_DTYPE, EVT_HEADER, SIG_DTYPE, SIG_HEADER, EvtHeader, read_evt, read_evt_header,
                           read_sig, write_evt, write_sig)


def test_layout_sizes_and_offsets():
    assert EVT_HEADER.size == 64
    assert EVENT_DTYPE.itemsize == 32
    assert [EVENT_DTYPE.fields[n][1] for n in EVENT_DTYPE.names] == [0, 8, 16, 24, 28, 29, 30, 31]
    assert SIG_HEADER.size == 32
    assert SIG_DTYPE.itemsize == 16


def test_header_bytes_match_spec():
    b = EvtHeader(20250601, "BTCUSDT", 0.1, 0.001, 7).pack()
    assert len(b) == 64
    assert b[:8] == b"MMEVT001"
    assert int.from_bytes(b[8:12], "little") == 1
    assert int.from_bytes(b[12:16], "little") == 20250601
    assert b[16:32] == b"BTCUSDT" + b"\0" * 9
    assert np.frombuffer(b[32:48], "<f8").tolist() == [0.1, 0.001]
    assert int.from_bytes(b[48:56], "little") == 7
    assert b[56:64] == b"\0" * 8


def test_evt_round_trip(tmp_path):
    ev = np.zeros(3, EVENT_DTYPE)
    ev["local_ts_us"] = [1, 2, 3]
    ev["exch_ts_us"] = [0, 1, 2]
    ev["qty_lots"] = [5, 0, 2**40]
    ev["price_ticks"] = [100, 101, 2**31 - 1]
    ev["type"] = [0, 0, 1]
    ev["side"] = [0, 1, 1]
    ev["flags"] = [1, 3, 2]
    p = tmp_path / "x.evt"
    write_evt(p, ev, 20250601, "ETHUSDT", 0.01, 0.001)
    assert p.stat().st_size == 64 + 3 * 32
    h = read_evt_header(p)
    assert (h.date, h.symbol, h.tick_size, h.lot_size, h.n_events, h.version) == (20250601, "ETHUSDT", 0.01,
                                                                                    0.001, 3, 1)
    for mm in (True, False):
        h2, back = read_evt(p, mmap=mm)
        assert h2 == h
        assert back.tobytes() == ev.tobytes()


def test_evt_bad_magic_and_truncation(tmp_path):
    p = tmp_path / "x.evt"
    write_evt(p, np.zeros(2, EVENT_DTYPE), 20250601, "BTCUSDT", 0.1, 0.001)
    data = p.read_bytes()
    (tmp_path / "bad.evt").write_bytes(b"XXXXXXXX" + data[8:])
    with pytest.raises(ValueError, match="magic"):
        read_evt(tmp_path / "bad.evt")
    (tmp_path / "short.evt").write_bytes(data[:-1])
    with pytest.raises(ValueError, match="size"):
        read_evt(tmp_path / "short.evt")


def test_sig_round_trip(tmp_path):
    p = tmp_path / "x.sig"
    ts = np.array([10, 20, 20, 35], np.int64)
    vals = np.array([0.5, -1.25, 0.0, 3e-5], np.float32)
    write_sig(p, ts, vals, 20250101, "BTCUSDT")
    assert p.stat().st_size == 32 + 4 * 16
    raw = p.read_bytes()
    assert raw[:8] == b"MMSIG001" and int.from_bytes(raw[12:16], "little") == 20250101
    h, rec = read_sig(p)
    assert (h.date, h.symbol, h.version) == (20250101, "BTCUSDT", 1)
    assert rec["ts_us"].tolist() == ts.tolist()
    assert rec["value"].tolist() == vals.tolist()
    assert (rec["reserved"] == 0).all()


def test_sig_rejects_unsorted_and_nan(tmp_path):
    with pytest.raises(ValueError):
        write_sig(tmp_path / "a.sig", np.array([2, 1]), np.array([0.0, 0.0]), 20250101, "X")
    with pytest.raises(ValueError):
        write_sig(tmp_path / "b.sig", np.array([1, 2]), np.array([0.0, np.nan]), 20250101, "X")
