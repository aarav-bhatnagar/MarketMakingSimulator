"""Walk-forward splits (SPEC 7) and the test-day ledger.

For sorted days d_1..d_N (1-based) and each test day d_i with i >= min_test_index (default 5):
train on d_1..d_{i-2} (expanding), validate on d_{i-1}, test on d_i.

The first four days must be exactly the fixed ``DEV_DATES`` (SPEC 7.1). They are never test
days, and global hyperparameters are chosen on them only. A missing file therefore stops the
run; it cannot move a later day into the development set.

``TestLedger`` enforces "a test day is touched exactly once" via the append-only
``results/test_ledger.jsonl``. The line is written *before* the test day's features are
loaded, so a crash after loading still counts as a use.
"""

from __future__ import annotations

import json
import os
import re
import time
from dataclasses import dataclass
from datetime import datetime, timezone
from pathlib import Path


# d1-d4 of the study, the same dates as kDevDays in cpp/apps/day_guard.hpp (a test compares them).
DEV_SYMBOLS = ("BTCUSDT", "ETHUSDT")
DEV_DATES = (20241201, 20250101, 20250201, 20250301)


def is_dev_day(symbol: str, day: int) -> bool:
    return symbol in DEV_SYMBOLS and int(day) in DEV_DATES


def is_synthetic_symbol(symbol: str) -> bool:
    """Generated feature files for tests. Every other symbol counts as real."""
    return symbol.startswith("SYN")


@dataclass(frozen=True)
class Fold:
    test_index: int  # 1-based i
    train_dates: tuple[int, ...]
    val_date: int
    test_date: int


def walk_forward_folds(dates: list[int], min_test_index: int = 5) -> list[Fold]:
    if min_test_index < 3:
        raise ValueError("min_test_index must be >= 3 (needs >= 1 train day and 1 validation day)")
    ds = sorted(dates)
    if len(set(ds)) != len(ds):
        raise ValueError("duplicate dates")
    dev = dev_days(ds, min_test_index)
    folds = []
    for i in range(min_test_index, len(ds) + 1):  # 1-based test index
        f = Fold(i, tuple(ds[: i - 2]), ds[i - 2], ds[i - 1])
        assert f.val_date < f.test_date and all(d < f.val_date for d in f.train_dates)
        assert f.test_date not in dev, "a tuning day can never be evaluated"
        folds.append(f)
    return folds


def dev_days(dates: list[int], min_test_index: int = 5) -> tuple[int, ...]:
    """The days on which hyperparameters are chosen: all four dev days for a test run
    (``min_test_index`` 5), or the ones before the evaluated dev day for a dev run (3 or 4)."""
    ds = tuple(sorted(int(d) for d in dates))
    if ds[:4] != DEV_DATES:
        raise ValueError(f"the first four days must be the dev days {DEV_DATES}, got {ds[:4]} (SPEC 7.1)")
    if not 3 <= min_test_index <= 5:
        raise ValueError(f"min_test_index {min_test_index}: must be 3, 4 or 5; a later value would tune on test days")
    return ds[: min_test_index - 1]


class TestDayReused(RuntimeError):
    __test__ = False


class NotTestedYet(RuntimeError):
    """A day cannot be tuned on before its test runs have finished."""


class SignalNotLogged(RuntimeError):
    """A model is used on a test day for which no registered signal run trained it."""


class PreregChanged(RuntimeError):
    """The ledger holds lines written under another pre-registration file."""


# Keys of every ledger line, whatever its stage (SPEC 7.1; kLedgerKeys in cpp/apps/day_guard.hpp).
LEDGER_KEYS = ("exp_id", "stage", "symbol", "day", "git_commit", "prereg_sha256", "run_id", "rerun_reason",
               "timestamp_utc", "n_previous")


_SAFE = re.compile(r"^[A-Za-z0-9_.\-]+$")


class TestLedger:
    """Append-only ``results/test_ledger.jsonl`` (SPEC 7.1, A1-B4).

    The file, line schema (``LEDGER_KEYS`` plus extras per stage), repeat rule and lock file
    are shared with ``mmsim`` (cpp/apps/day_guard.hpp). ``record`` raises ``TestDayReused`` if
    (exp_id, stage, symbol, day) is already in the ledger, unless an explicit ``rerun_reason``
    is given (the repeat is then logged with that reason), and ``PreregChanged`` if an earlier
    line has another ``prereg_sha256``. ``stage`` is ``signal`` for this package (predictions
    and IC on the test day) and ``simulate`` for mmsim. Lines with ``sim_index`` > 0 are later
    steps of one fill_matched search, so they are not uses of their own. ``result`` lines
    say that a test run of mmsim has finished.

    ``validation`` lines are tuning runs on a test day that is the validation day of a later
    fold. ``check`` raises ``NotTestedYet`` for them unless the day has finished test runs of
    both primary strategies, and of the line's own ablation and strategy.

    Check-and-append runs under an exclusive lock file so two processes cannot both pass
    the check. Lines are never rewritten or deleted.
    """

    __test__ = False  # not a pytest class

    def __init__(self, path: Path):
        self.path = Path(path)
        self.lock = self.path.with_name(self.path.name + ".lock")

    def entries(self) -> list[dict]:
        if not self.path.exists():
            return []
        with open(self.path, encoding="utf-8") as f:
            out = [json.loads(line) for line in f if line.strip()]
        for n, e in enumerate(out, 1):
            missing = [k for k in LEDGER_KEYS if k not in e]
            if missing:
                raise ValueError(f"{self.path}: entry {n} lacks {', '.join(missing)} (SPEC 7.1)")
        return out

    def uses(self, exp_id: str, symbol: str, day: int, stage: str = "signal") -> list[dict]:
        return [e for e in self.entries() if (e["exp_id"], e["stage"], e["symbol"], int(e["day"])) ==
                (exp_id, stage, symbol, int(day)) and e.get("sim_index", 0) == 0]

    def tested(self, symbol: str, day: int) -> set[tuple[str, str]]:
        """(ablation, strategy) of the day's finished test runs (arm ``as``, checks passed)."""
        return {(e.get("ablation"), e.get("strategy")) for e in self.entries()
                if (e["stage"], e["symbol"], int(e["day"]), e.get("arm")) == ("result", symbol, int(day), "as")
                and e.get("checks_ok") is True}

    def arms_tested(self, symbol: str, day: int, variant: str = "primary") -> bool:
        """Have both primary arms and the AS+ML arm of ``variant`` finished? Before that, no
        prediction metric of the variant's model on this day may be shown (SPEC 7.1)."""
        return {("primary", "as"), ("primary", "as_ml"), (variant, "as_ml")} <= self.tested(symbol, day)

    def require_signal(self, symbol: str, test_day: int, model_sha256: str, prereg_sha256: str | None,
                       variants: list[str]) -> dict:
        """The ``signal`` line of the fold that tests ``test_day`` with this model, or
        ``SignalNotLogged``. Call it before any AS+ML run or score on real data.

        ``test_day`` is the fold's test day, also when the model is tuned on the day before it.
        ``variants``: ``mmml.prereg.same_model``. Same rule as check_signal_line in mmsim: a
        later fold's model may have been stopped early on ``test_day``, and its line names
        another day."""
        for e in self.entries():
            if (e["stage"], e["symbol"], int(e["day"]), e.get("model_sha256"), e["prereg_sha256"]) == \
                    ("signal", symbol, int(test_day), model_sha256, prereg_sha256) and e.get("variant") in variants:
                return e
        raise SignalNotLogged(f"{self.path} has no signal line of {symbol} {test_day} for model {model_sha256} "
                              f"and variant {' or '.join(variants)}")

    def check(self, exp_id: str, symbol: str, day: int, stage: str = "signal", rerun_reason: str | None = None,
              prereg_sha256: str | None = None, strategy: str = "as", ablation: str = "primary"):
        for e in self.entries():
            if e["prereg_sha256"] != prereg_sha256:
                raise PreregChanged(f"prereg_sha256: this run has {prereg_sha256}, but {self.path} holds a line with "
                                    f"{e['prereg_sha256']} (run {e['run_id']}); the pre-registration is frozen")
        prev = self.uses(exp_id, symbol, day, stage)
        if prev and not (rerun_reason and rerun_reason.strip()):
            raise TestDayReused(
                f"test day {symbol} {day} was already evaluated {len(prev)}x for experiment {exp_id!r} "
                f"(stage {stage}, ledger {self.path}); a test day is touched once - use a new exp_id, or pass "
                f"an explicit rerun reason (it is logged)")
        if stage == "validation":
            missing = {("primary", "as"), ("primary", "as_ml"), (ablation, strategy)} - self.tested(symbol, day)
            if missing:
                raise NotTestedYet(f"{symbol} {day} cannot be tuned on before it is tested; {self.path} has no "
                                   f"finished test run of {', '.join('/'.join(m) for m in sorted(missing))}")
        return prev

    def record(self, exp_id: str, symbol: str, day: int, *, stage: str = "signal", git_commit: str | None = None,
               prereg_sha256: str | None = None, run_id: str | None = None, rerun_reason: str | None = None,
               **extra) -> dict:
        if not _SAFE.match(exp_id):
            raise ValueError(f"exp_id must match {_SAFE.pattern}: {exp_id!r}")
        self.path.parent.mkdir(parents=True, exist_ok=True)
        fd = self._acquire()
        try:
            prev = self.check(exp_id, symbol, day, stage, rerun_reason, prereg_sha256,
                              extra.get("strategy", "as"), extra.get("ablation", "primary"))
            rec = {"exp_id": exp_id, "stage": stage, "symbol": symbol, "day": int(day), "git_commit": git_commit,
                   "prereg_sha256": prereg_sha256, "timestamp_utc": datetime.now(timezone.utc).isoformat(),
                   "run_id": run_id, "rerun_reason": rerun_reason, "n_previous": len(prev), **extra}
            with open(self.path, "a", encoding="utf-8", newline="\n") as f:
                f.write(json.dumps(rec, sort_keys=True) + "\n")
                f.flush()
                os.fsync(f.fileno())
            return rec
        finally:
            os.close(fd)
            os.remove(self.lock)

    def _acquire(self, timeout_s: float = 60.0) -> int:
        t0 = time.monotonic()
        while True:
            try:
                return os.open(self.lock, os.O_CREAT | os.O_EXCL | os.O_WRONLY)
            except (FileExistsError, PermissionError):  # Windows: PermissionError while it is being deleted
                if time.monotonic() - t0 > timeout_s:
                    raise TimeoutError(f"ledger lock {self.lock} held for > {timeout_s}s (stale? delete it)")
                time.sleep(0.05)


class DevLedger(TestLedger):
    """``results/dev_ledger.jsonl``: the same line format and repeat rule, for dev days only.

    Development comes before the pre-registration and is not bound by it, so ``prereg_sha256``
    is null in every line, also when ``configs/prereg.json`` exists.
    """

    def check(self, exp_id, symbol, day, stage="signal", rerun_reason=None, prereg_sha256=None, *args):
        if not is_dev_day(symbol, day):
            raise ValueError(f"{symbol} {day} is not a dev day, so it cannot go into the dev ledger {self.path}")
        if prereg_sha256 is not None:
            raise ValueError("the dev ledger takes no prereg_sha256")
        return super().check(exp_id, symbol, day, stage, rerun_reason, None, *args)
