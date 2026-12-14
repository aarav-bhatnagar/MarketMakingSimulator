"""Statistics for strategy evaluation (SPEC §8): point metrics and bootstrap inference.

Method choices, references, validation results and proposed doc text: see NOTES.md in
this directory.

* :mod:`.metrics` - Sharpe (√525600), per-day Sharpe, PnL, drawdown, inventory/fill stats.
* :mod:`.autocorr` - Politis–White (2004/2009) block length, Lo (2002) adjusted Sharpe.
* :mod:`.panel` - inputs keyed by (symbol, date); dates resampled jointly across symbols.
* :mod:`.bootstrap` - day-aware stationary bootstrap: Sharpe CIs (percentile, BCa,
  studentized) and the paired ΔSharpe (primary: studentized, Ledoit–Wolf 2008).
* :mod:`.daylevel` - Wilcoxon signed-rank + day-cluster bootstrap on daily ΔPnL.
* :mod:`.multiple` - Holm adjustment for the ablation family.
"""

from .autocorr import BlockLength, LoSharpe, optimal_block_length, sharpe_lo_adjusted
from .bootstrap import (
    DEFAULT_RESAMPLES,
    SharpeCI,
    SharpeDiff,
    lo_sharpe_se,
    sharpe_ci,
    sharpe_diff_ci,
    stationary_bootstrap_indices,
)
from .daylevel import DayLevel, daily_delta_test, daily_values_test
from .metrics import (
    MINUTES_PER_YEAR,
    adverse_selection,
    concat_days,
    equity_to_changes,
    inventory_stats,
    maker_ratio,
    max_drawdown,
    mid_asof,
    pnl_summary,
    sharpe,
    sharpe_per_day,
    split_by_day,
    spread_captured,
)
from .multiple import holm
