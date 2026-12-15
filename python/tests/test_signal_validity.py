"""scripts/check_signal_validity.py against a plain dictionary book."""

import importlib.util
from pathlib import Path

import numpy as np

from mmml.data.evt import EVENT_DTYPE

_spec = importlib.util.spec_from_file_location("csv_check", Path(__file__).resolve().parents[2] /
                                               "scripts" / "check_signal_validity.py")
chk = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(chk)


def _events(n=6000, seed=3):
    rng = np.random.default_rng(seed)
    ev = np.zeros(n, EVENT_DTYPE)
    ev["local_ts_us"] = np.sort(rng.integers(0, n * 3, n))  # many equal timestamps
    ev["type"] = rng.random(n) < 0.1
    ev["side"] = rng.integers(0, 2, n)
    off = rng.geometric(0.1, n)
    ev["price_ticks"] = np.where(ev["side"] == 0, 5000 - off, 5000 + off)
    ev["qty_lots"] = rng.integers(0, 4, n)
    for a, b in ((0, 40), (3000, 3050)):  # two snapshot blocks
        ev["flags"][a:b] = 1
    return ev


def _naive(ev, cut):
    book, snap = ({}, {}), False
    for e in ev[ev["local_ts_us"] <= cut]:
        if e["type"]:
            continue
        s = bool(e["flags"] & 1)
        if s and not snap:
            book = ({}, {})
        snap = s
        book[e["side"]][int(e["price_ticks"])] = int(e["qty_lots"])
    b = max((p for p, q in book[0].items() if q), default=-1)
    a = min((p for p, q in book[1].items() if q), default=-1)
    return b, book[0].get(b, 0), a, book[1].get(a, 0)


def test_state_at_each_cut_matches_a_dictionary_book():
    ev = _events()
    cuts = np.unique(np.random.default_rng(1).integers(-5, 18_100, 120))
    want = [_naive(ev, c) for c in cuts]
    for size in (1, 7, 997, 10_000):  # chunk borders inside runs of equal timestamps too
        got = chk.top_of_book_at((ev[i:i + size] for i in range(0, len(ev), size)), cuts)
        np.testing.assert_array_equal(got, want)


def test_events_after_the_cut_have_no_effect():
    ev = _events()
    cuts = np.array([4000, 8000, 9000])
    base = chk.top_of_book_at([ev], cuts)
    for k, c in enumerate(cuts):
        n = np.searchsorted(ev["local_ts_us"], c, side="right")
        np.testing.assert_array_equal(chk.top_of_book_at([ev[:n]], cuts[:k + 1]), base[:k + 1])
