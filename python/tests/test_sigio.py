""".sig v2 writer/reader, and the Python <-> C++ round-trip fixture.

``cpp/tests/fixtures/sig_v2_roundtrip.sig`` is written by ``write_sig_v2`` from FIXTURE below.
This test asserts the writer still produces those exact bytes; ``cpp/tests/test_sig_stream.cpp``
reads the same file with ``mmsim::SigStream`` and checks the same values. Regenerate with
``MMML_REGEN_FIXTURES=1`` (and update the C++ expectations if FIXTURE changes).
"""

import hashlib
import os
from pathlib import Path

import numpy as np
import pytest

from mmml.data.evt import read_sig, write_sig
from mmml.ml.sigio import (SIG_V2_HEADER, SigMeta, from_run, main, read_sig_any, read_sig_v3, visible_ts, write_sig_v2,
                           write_sig_v3)

FIXTURE_PATH = Path(__file__).resolve().parents[2] / "cpp" / "tests" / "fixtures" / "sig_v2_roundtrip.sig"
FIXTURE_META = SigMeta(date=20250601, symbol="BTCUSDT", horizon_us=1_000_000, model_latency_us=1000,
                       model_id="fixture_model_v2", model_sha256=hashlib.sha256(b"mmsim sig fixture").hexdigest())
FIXTURE_TS = np.array([1_000_000, 1_100_000, 1_100_000, 1_200_000, 5_000_000], dtype=np.int64)
FIXTURE_VAL = np.array([0.5, -0.25, 0.125, 1.5e-4, -3.0e-5])


def test_roundtrip_fixture_bytes(tmp_path):
    p = write_sig_v2(tmp_path / "f.sig", FIXTURE_TS, FIXTURE_VAL, FIXTURE_META)
    if os.environ.get("MMML_REGEN_FIXTURES"):
        FIXTURE_PATH.parent.mkdir(parents=True, exist_ok=True)
        FIXTURE_PATH.write_bytes(p.read_bytes())
    assert FIXTURE_PATH.read_bytes() == p.read_bytes(), "writer output drifted from the C++ fixture"
    meta, rec = read_sig_any(FIXTURE_PATH)
    assert meta == FIXTURE_META
    np.testing.assert_array_equal(rec["ts_us"], FIXTURE_TS)
    np.testing.assert_array_equal(rec["value"], FIXTURE_VAL.astype(np.float32))
    assert len(FIXTURE_PATH.read_bytes()) == 128 + 16 * len(FIXTURE_TS)


def test_header_layout_is_v1_prefix(tmp_path):
    p = write_sig_v2(tmp_path / "a.sig", FIXTURE_TS[:1], FIXTURE_VAL[:1], FIXTURE_META)
    b = p.read_bytes()
    assert b[:8] == b"MMSIG001" and int.from_bytes(b[8:12], "little") == 2
    assert int.from_bytes(b[12:16], "little") == 20250601 and b[16:23] == b"BTCUSDT"
    f = SIG_V2_HEADER.unpack_from(b)
    assert f[4:7] == (1_000_000, 1000, 1)
    with pytest.raises(ValueError, match="version"):
        read_sig(p)  # the v1 reader rejects v2 cleanly instead of misparsing


def test_reads_v1(tmp_path):
    p = tmp_path / "v1.sig"
    write_sig(p, FIXTURE_TS, FIXTURE_VAL, 20250601, "ETHUSDT")
    meta, rec = read_sig_any(p)
    assert (meta.version, meta.symbol, meta.date, meta.model_id) == (1, "ETHUSDT", 20250601, "")
    np.testing.assert_array_equal(rec["ts_us"], FIXTURE_TS)


def test_visible_ts_adds_latency_once():
    rec = np.zeros(2, dtype=[("ts_us", "<i8")])
    rec["ts_us"] = [100, 200]
    np.testing.assert_array_equal(visible_ts(rec, 1000), [1100, 1200])


@pytest.mark.parametrize("ts,val,meta,msg", [
    ([2, 1], [0.0, 0.0], FIXTURE_META, "non-decreasing"),
    ([-1, 1], [0.0, 0.0], FIXTURE_META, "non-negative"),
    ([1, 2], [0.0, np.nan], FIXTURE_META, "finite"),
    ([1, 2], [0.0, 1e40], FIXTURE_META, "finite"),  # overflows float32
    ([1], [0.0], SigMeta(1, "X", model_id="m" * 33), "model_id"),
    ([1], [0.0], SigMeta(1, "X", model_sha256="ab"), "sha256"),
    ([1], [0.0], SigMeta(1, "X", model_latency_us=-1), ">= 0"),
])
def test_writer_rejects(tmp_path, ts, val, meta, msg):
    with pytest.raises(ValueError, match=msg):
        write_sig_v2(tmp_path / "x.sig", np.array(ts), np.array(val), meta)


def test_reader_rejects_count_mismatch(tmp_path):
    p = write_sig_v2(tmp_path / "a.sig", FIXTURE_TS, FIXTURE_VAL, FIXTURE_META)
    p.write_bytes(p.read_bytes()[:-16])
    with pytest.raises(ValueError, match="records"):
        read_sig_any(p)


def _mini_run(tmp_path, train_dates=(20250601, 20250602, 20250603), val=20250604, test=20250605):
    """A minimal walk-forward run dir: config + one fold json + model file + v1 val/test sigs."""
    import json

    from mmml.ml.rundir import file_hash

    rd = tmp_path / "run"
    (rd / "folds").mkdir(parents=True)
    (rd / "models").mkdir()
    (rd / "config.json").write_text(json.dumps({"horizon_us": 1_000_000}))
    model_text = "tree\nversion=v4\n"
    mpath = rd / "models" / f"SYNBTC_{test}.txt"
    mpath.write_text(model_text)  # CRLF on Windows, as walkforward writes it
    sha = hashlib.sha256(model_text.encode()).hexdigest()  # FrozenModel.fingerprint
    sd = rd / "sig" / "SYNBTC" / f"fold_{test}"
    sig = {}
    for role, d in (("val", val), ("test", test)):
        p = sd / f"SYNBTC_{d}.{role}.sig"
        write_sig(p, FIXTURE_TS, FIXTURE_VAL, d, "SYNBTC")
        sig[role] = file_hash(p)
    fold = {"symbol": "SYNBTC", "test_date": test, "val_date": val, "train_dates": list(train_dates),
            "model_sha256": sha, "model_path": str(mpath), "sig": sig}
    (rd / "folds" / f"SYNBTC_{test}.json").write_text(json.dumps(fold))
    return rd, sha, sd


def test_from_run_cli(tmp_path):
    import json

    rd, sha, sd = _mini_run(tmp_path)
    assert main(["from-run", str(rd), "--model-latency-us", "2000"]) == 0
    meta, rec = read_sig_any(rd / "sig_v2" / "SYNBTC" / "fold_20250605" / "SYNBTC_20250605.test.sig")
    assert meta == SigMeta(20250605, "SYNBTC", 1_000_000, 2000, "SYNBTC_20250605", sha)
    np.testing.assert_array_equal(rec["ts_us"], FIXTURE_TS)  # unshifted
    man = json.loads((rd / "sig_v2" / "manifest.json").read_text())
    assert [m["role"] for m in man["files"]] == ["val", "test"]
    # a tampered source is refused
    p = sd / "SYNBTC_20250605.test.sig"
    p.write_bytes(p.read_bytes()[:-16])
    with pytest.raises(ValueError, match="hash"):
        from_run(rd)


@pytest.mark.parametrize("train,val,test", [
    ((20250601, 20250604), 20250604, 20250605),  # train overlaps val
    ((20250601, 20250602), 20250605, 20250605),  # val == test
    ((20250601, 20250602), 20250606, 20250605),  # val after test
    ((), 20250604, 20250605),                     # no training days recorded
])
def test_from_run_rejects_bad_fold_dates(tmp_path, train, val, test):
    rd, _, _ = _mini_run(tmp_path, train, val, test)
    with pytest.raises(ValueError, match="max\\(train\\) < val < test"):
        from_run(rd)


def test_from_run_rejects_model_hash_mismatch(tmp_path):
    rd, _, _ = _mini_run(tmp_path)
    (rd / "models" / "SYNBTC_20250605.txt").write_text("tree\nversion=v4\nedited\n")
    with pytest.raises(ValueError, match="model_sha256"):
        from_run(rd)


def test_from_run_on_real_walkforward_run(tmp_path):
    """The model-hash check accepts what walkforward actually writes."""
    from test_ml_walkforward import _run, _write

    rd = _run(_write(tmp_path / "feat"), tmp_path, "sigio")
    man = from_run(rd)
    assert sum(m["role"] == "test" for m in man) == 3
    for m in man:
        meta, _ = read_sig_any(m["path"])
        assert meta.model_sha256 == m["model_sha256"] and meta.horizon_us == 1_000_000


def test_from_run_needs_the_signal_line_of_a_real_test_day(tmp_path, monkeypatch):
    from mmml.ml import rundir
    from mmml.ml.splits import SignalNotLogged, TestLedger
    rd, sha, _ = _mini_run(tmp_path)
    for f in [*rd.rglob("*SYNBTC*")][::-1]:  # the same run under a real name
        f.rename(f.with_name(f.name.replace("SYNBTC", "BTCUSDT")))
    f = rd / "folds" / "BTCUSDT_20250605.json"
    f.write_text(f.read_text().replace("SYNBTC", "BTCUSDT"))
    (rd / "config.json").write_text('{"horizon_us": 1000000, "variant": "primary", "prereg": {"sha256": "p"}}')
    monkeypatch.setattr(rundir, "DEFAULT_LEDGER", tmp_path / "ledger.jsonl")
    with pytest.raises(SignalNotLogged, match="BTCUSDT 20250605"):
        from_run(rd)
    led = TestLedger(tmp_path / "ledger.jsonl")
    led.record("e", "BTCUSDT", 20250605, prereg_sha256="p", model_sha256=sha, variant="obi")
    with pytest.raises(SignalNotLogged):
        from_run(rd)
    led.record("e2", "BTCUSDT", 20250605, prereg_sha256="p", model_sha256=sha, variant="primary")
    assert not (rd / "sig_v2").exists()


V3_PATH = FIXTURE_PATH.with_name("sig_v3_roundtrip.sig")
V3_DIST = [0.0, 1.0, 4.0]
V3_BID = np.array([[-3.0, -2.0, 1.0], [-4.0, -4.0, -4.0]])
V3_ASK = np.array([[0.5, 0.25, -0.5], [2.0, 3.0, 9.0]])


def test_v3_roundtrip_fixture_bytes(tmp_path):
    p = write_sig_v3(tmp_path / "f.sig", FIXTURE_TS[:2], [966841.5, 966842.0], V3_DIST, V3_BID, V3_ASK, FIXTURE_META)
    if os.environ.get("MMML_REGEN_FIXTURES"):
        V3_PATH.write_bytes(p.read_bytes())
    assert V3_PATH.read_bytes() == p.read_bytes(), "writer output drifted from the C++ fixture"
    meta, dist, rec = read_sig_v3(p)
    assert (meta.version, meta.symbol, meta.horizon_us, meta.model_sha256) == (3, "BTCUSDT", 1_000_000, FIXTURE_META.model_sha256)
    np.testing.assert_array_equal(dist, V3_DIST)
    np.testing.assert_array_equal(rec["ts_us"], FIXTURE_TS[:2])
    np.testing.assert_array_equal(rec["mid_ticks"], np.float32([966841.5, 966842.0]))
    np.testing.assert_array_equal(rec["bid"], V3_BID)
    np.testing.assert_array_equal(rec["ask"], V3_ASK)
    with pytest.raises(ValueError, match="version"):
        read_sig_any(p)  # a mid-forecast reader cannot misread it


@pytest.mark.parametrize("change", [{"dist_bp": [0.0, 0.0, 4.0]}, {"mid_ticks": [0.0, 1.0]}, {"bid": V3_BID[:, :2]},
                                    {"ask": V3_ASK * np.nan}, {"ts_us": [2, 1]}])
def test_v3_rejects_bad_input(tmp_path, change):
    a = dict(ts_us=[1, 2], mid_ticks=[10.0, 10.0], dist_bp=V3_DIST, bid=V3_BID, ask=V3_ASK)
    with pytest.raises(ValueError):
        write_sig_v3(tmp_path / "x.sig", **{**a, **change}, meta=FIXTURE_META)
