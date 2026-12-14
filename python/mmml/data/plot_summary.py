"""Plot events per symbol-day from ``results/summary/data_summary.csv`` (written by
:mod:`mmml.data.summary`) to ``docs/images/data_summary.png``.

CLI::

    set PYTHONPATH=python
    .venv\\Scripts\\python -m mmml.data.plot_summary [--csv ...] [--out ...]
"""

from __future__ import annotations

import argparse
import csv
import sys
from datetime import date
from pathlib import Path

import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt  # noqa: E402
import numpy as np  # noqa: E402

from .download import REPO_ROOT  # noqa: E402

DEFAULT_CSV = REPO_ROOT / "results" / "summary" / "data_summary.csv"
DEFAULT_OUT = REPO_ROOT / "docs" / "images" / "data_summary.png"
COLORS = {"BTCUSDT": "#1F4E99", "ETHUSDT": "#B4442C"}
LABELS = {"BTCUSDT": "BTCUSDT", "ETHUSDT": "ETHUSDT"}
INK, INK_MUTED, GRID = "#222222", "#555555", "#E3E3E3"


def load(csv_path: Path) -> dict[str, dict[str, tuple[int, int]]]:
    """{symbol: {date: (n_events, n_trades)}}"""
    out: dict[str, dict[str, tuple[int, int]]] = {}
    with open(csv_path, newline="") as fh:
        for r in csv.DictReader(fh):
            out.setdefault(r["symbol"], {})[r["date"]] = (int(r["n_events"]), int(r["n_trades"]))
    if not out:
        raise ValueError(f"{csv_path}: no rows")
    return out


def plot(data: dict[str, dict[str, tuple[int, int]]], out: Path) -> Path:
    symbols = [s for s in COLORS if s in data] + sorted(s for s in data if s not in COLORS)
    dates = sorted({d for s in symbols for d in data[s]})
    x = np.arange(len(dates))
    width = 0.38
    gap = 0.02  # small surface gap between the paired bars

    plt.rcParams.update({"font.family": "DejaVu Sans", "font.size": 9, "axes.edgecolor": INK_MUTED,
                         "axes.labelcolor": INK, "xtick.color": INK_MUTED, "ytick.color": INK_MUTED})
    fig, ax = plt.subplots(figsize=(10, 4.4), dpi=150)
    ymax = max(v[0] for s in symbols for v in data[s].values()) / 1e6
    for k, sym in enumerate(symbols):
        offs = (k - (len(symbols) - 1) / 2) * width
        ev = np.array([data[sym].get(d, (0, 0))[0] for d in dates]) / 1e6
        tr = np.array([data[sym].get(d, (0, 0))[1] for d in dates]) / 1e6
        ax.bar(x + offs, ev, width - gap, color=COLORS.get(sym, "#777777"), label=LABELS.get(sym, sym), zorder=2)
        for xi, e, t in zip(x + offs, ev, tr):
            if e > 0:
                ax.text(xi, e + ymax * 0.012, f"{100 * t / e:.1f}%", ha="center", va="bottom", fontsize=6.5,
                        color=INK_MUTED, rotation=90)

    ax.set_xticks(x)
    ax.set_xticklabels([date.fromisoformat(d).strftime("%b\n%Y") for d in dates])
    ax.set_ylabel("events per day (millions)")
    ax.set_ylim(0, ymax * 1.16)
    ax.yaxis.grid(True, color=GRID, linewidth=0.8, zorder=0)
    ax.set_axisbelow(True)
    for side in ("top", "right"):
        ax.spines[side].set_visible(False)
    ax.spines["left"].set_color(GRID)
    ax.tick_params(axis="both", length=0)
    total = sum(v[0] for s in symbols for v in data[s].values())
    ax.set_title(f"Events per symbol-day in the .evt files ({len(dates)} days x {len(symbols)} symbols, "
                 f"{total / 1e9:.2f}B events total)", loc="left", fontsize=10.5, color=INK, pad=12)
    ax.text(0, 1.005, "Label above each bar: trades as % of the day's events (the rest are L2 book updates). "
            "Tardis.dev free samples, 1st of each month.", transform=ax.transAxes, fontsize=7.5, color=INK_MUTED)
    ax.legend(frameon=False, loc="upper left", bbox_to_anchor=(0.0, 0.97), ncol=len(symbols), fontsize=8.5,
              handlelength=1.2)
    fig.tight_layout()
    out = Path(out)
    out.parent.mkdir(parents=True, exist_ok=True)
    fig.savefig(out, dpi=150, facecolor="white")
    plt.close(fig)
    return out


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description="Plot events per symbol-day to docs/images/data_summary.png.")
    ap.add_argument("--csv", type=Path, default=DEFAULT_CSV)
    ap.add_argument("--out", type=Path, default=DEFAULT_OUT)
    args = ap.parse_args(argv)
    out = plot(load(args.csv), args.out)
    print(f"{out} ({out.stat().st_size / 1024:.0f} KB)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
