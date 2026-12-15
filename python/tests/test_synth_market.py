import hashlib
import json
from pathlib import Path

import numpy as np

from mmml import synth_market as sm

DEMO = Path(__file__).resolve().parents[2] / "site" / "public" / "demo"


def test_small_market_is_valid_and_seeded():
    ev = sm.generate(seed=3, minutes=1)
    assert ev.tobytes() == sm.generate(seed=3, minutes=1).tobytes()
    assert ev.tobytes() != sm.generate(seed=4, minutes=1).tobytes()
    assert (np.diff(ev["local_ts_us"]) >= 0).all() and (ev["local_ts_us"] > ev["exch_ts_us"]).all()
    assert (ev["qty_lots"][ev["type"] == 1] > 0).all() and (ev["qty_lots"] >= 0).all()
    book = ({}, {})
    for q, px, typ, side in zip(*(ev[c].tolist() for c in ("qty_lots", "price_ticks", "type", "side"))):
        if typ == 1:
            continue
        if q:
            book[side][px] = q
        else:
            del book[side][px]  # only existing levels are deleted
        if book[0] and book[1]:
            assert max(book[0]) < min(book[1])


def test_signal_has_no_lookahead():
    ev = sm.generate(seed=3, minutes=1)
    ts, val = sm.imbalance_signal(ev)
    assert len(ts) > 500 and np.abs(val).max() > 0
    cut = int(ts[len(ts) // 2])
    later = ev.copy()
    later["qty_lots"][(later["local_ts_us"] > cut) & (later["qty_lots"] > 0)] *= 7
    later["qty_lots"][(later["local_ts_us"] > cut) & (later["side"] == 0) & (later["qty_lots"] > 0)] += 5000
    ts2, val2 = sm.imbalance_signal(later)
    assert (val[ts <= cut] == val2[ts2 <= cut]).all()
    assert (val[ts > cut] != val2[ts2 > cut]).any()


def test_shipped_demo_is_this_generator():
    m = json.loads((DEMO / "manifest.json").read_text())
    assert m["source"] == "synthetic" and m["symbol"] == sm.SYMBOL
    ev = sm.generate(m["seed"], m["minutes"])
    assert hashlib.sha256(ev.tobytes()).hexdigest() == m["events_sha256"]
