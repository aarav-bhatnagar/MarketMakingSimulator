"""Input normalisation for the bootstrap: per-day lists or ``{(symbol, date): series}``.

The resampling unit is the **calendar date**. When several symbols trade on the same
date (BTC and ETH), their minute series are kept aligned and resampled *jointly*: a
block covering minutes [o, o+L) of date d takes those minutes from every symbol on d.
This preserves the cross-symbol dependence within a date (SPEC §8, A1-S8).

Internally every date contributes one row per scored minute; strategy data enter as
*aggregated columns* over symbols (count, Σx, Σx², ...). All statistics we bootstrap are
functions of such sums, so the joint resample is exact.
"""

from __future__ import annotations

from collections.abc import Hashable, Mapping, Sequence
from dataclasses import dataclass

import numpy as np

from .metrics import as_day_list

PanelInput = Mapping[tuple[str, Hashable], np.ndarray] | Sequence[np.ndarray] | np.ndarray


@dataclass(frozen=True)
class DayLayout:
    """Index bookkeeping for a series made of consecutive days (dates)."""

    lengths: np.ndarray  # (D,) rows per date
    starts: np.ndarray  # (D,) global row of each date's first minute
    day_of: np.ndarray  # (T,) date index of each row
    offset_of: np.ndarray  # (T,) minute position within its date

    @property
    def n(self) -> int:
        return int(self.day_of.size)

    @property
    def n_days(self) -> int:
        return int(self.lengths.size)

    @classmethod
    def from_lengths(cls, lengths) -> DayLayout:
        lengths = np.asarray(lengths, dtype=np.int64).ravel()
        if lengths.size == 0 or np.any(lengths <= 0):
            raise ValueError("day lengths must be positive")
        starts = np.concatenate([[0], np.cumsum(lengths)[:-1]]).astype(np.int64)
        day_of = np.repeat(np.arange(lengths.size, dtype=np.int64), lengths)
        offset_of = np.arange(day_of.size, dtype=np.int64) - starts[day_of]
        return cls(lengths, starts, day_of, offset_of)


@dataclass(frozen=True)
class Panel:
    """One strategy's PnL on a set of dates, each date holding >= 1 aligned symbol series."""

    dates: list  # sorted date keys
    symbols: list[list[str]]  # per date, sorted symbols present
    series: list[np.ndarray]  # per date, array (n_symbols, n_minutes)
    layout: DayLayout

    def key_signature(self) -> list[tuple]:
        return [(d, tuple(s), a.shape) for d, s, a in zip(self.dates, self.symbols, self.series)]

    def count_col(self) -> np.ndarray:
        """Number of symbol-minutes per row."""
        return np.concatenate([np.full(a.shape[1], a.shape[0], dtype=np.float64) for a in self.series])

    def sum_col(self, power: int = 1) -> np.ndarray:
        """Σ over symbols of x**power per row."""
        return np.concatenate([(a**power).sum(axis=0) for a in self.series])

    def flat(self) -> np.ndarray:
        """All symbol-minutes concatenated (date-major, then symbol)."""
        return np.concatenate([a.ravel() for a in self.series])

    def daily_totals(self) -> np.ndarray:
        """Per date: Σ over symbols and minutes."""
        return np.array([a.sum() for a in self.series])

    def n_symbols(self) -> np.ndarray:
        return np.array([a.shape[0] for a in self.series], dtype=np.int64)


def to_panel(data: PanelInput) -> Panel:
    """Normalise input.

    * ``Sequence`` of 1-D arrays (or one 1-D array): one symbol, one entry per day, in
      chronological order.
    * ``Mapping[(symbol, date) -> 1-D array]``: entries sharing a date are grouped and
      resampled jointly. Symbols on the same date must have the same number of scored
      minutes (aligned on the same local 1-min grid). Dates must be sortable.
    """
    if isinstance(data, Mapping):
        by_date: dict = {}
        for key, arr in data.items():
            if not (isinstance(key, tuple) and len(key) == 2):
                raise ValueError("mapping keys must be (symbol, date) tuples")
            sym, date = key
            by_date.setdefault(date, {})[sym] = arr
        dates = sorted(by_date)
        symbols, series = [], []
        for d in dates:
            syms = sorted(by_date[d])
            arrs = as_day_list([by_date[d][s] for s in syms])
            if len({a.size for a in arrs}) != 1:
                raise ValueError(f"symbols on date {d!r} have different series lengths")
            symbols.append(syms)
            series.append(np.vstack(arrs))
    else:
        arrs = as_day_list(data)
        dates = list(range(len(arrs)))
        symbols = [[""] for _ in arrs]
        series = [a[None, :] for a in arrs]
    layout = DayLayout.from_lengths([a.shape[1] for a in series])
    return Panel(dates, symbols, series, layout)


def check_same_structure(a: Panel, b: Panel) -> None:
    if a.key_signature() != b.key_signature():
        raise ValueError("baseline and candidate must cover the same (symbol, date) keys and minutes")
