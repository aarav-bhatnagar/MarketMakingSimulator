# mmml.stats: method notes (source text for docs/RESEARCH.md and docs/PROJECT.md §8)

All numbers below come from synthetic data with known truth (`python/tests/test_stats_*.py`).
They validate the machinery and are not strategy results.

## Inputs
For each strategy we take the 1-min mark-to-mid equity changes (USDT, net of fees) on the scored
minutes of each test day. The input is either a per-day list (one symbol) or
`{(symbol, date): series}`. Symbols on the same date must share the same minute grid.
Baseline and candidate must cover identical keys and minutes.

## Point metrics (`metrics.py`, `autocorr.py`)
- **Sharpe** = mean/std(ddof=1)·√525600 over the concatenated series. The pooled figure uses all symbol-minutes.
- **Lo (2002) adjusted Sharpe**: `η(q)·SR`, with `η(q) = q/√(q + 2Σ_{k<q}(q−k)ρ_k)` and q = 525600.
  - ρ_k is estimated within days and used up to the Politis–White bandwidth M; beyond M it is taken as 0. If M = 0, no adjustment is made.
  - Verified for AR(1) with φ = 0.5: η/√q ≈ √((1−φ)/(1+φ)).
- **Per-day Sharpe**, total and per-day PnL, and max drawdown of the chained equity path. The path starts at 0, so a first-minute loss counts.
- **Fill and inventory helpers** take plain arrays:
  - mean |q| and time at limit, optionally time-weighted;
  - maker ratio, optionally volume-weighted;
  - spread captured;
  - adverse selection as `side·(mid(t+1s) − mid(t))` using a backward as-of mid. It is NaN past the last mid sample, so there is no extrapolation past day end.

## Resampling scheme
- **Stationary bootstrap** (Politis–Romano 1994), B = 10,000, seeded `numpy.random.Generator`.
  - Block lengths are Geometric(1/b).
  - Block starts are uniform over all date-minutes.
  - **A block wraps circularly inside the date where it starts**, so it never spans two days. This is asserted by construction in a test that tags every resampled index with its day.
- Why this scheme over the alternatives:
  - *Truncating at day end* breaks the uniform marginal, because early-in-day minutes would be under-sampled.
  - *Per-day stratified resampling* fixes each day's weight and removes between-day variation of the mean. That under-states the uncertainty about a future day.
  - The only artefact of wrapping is a within-day seam (end of day followed by start of the same day). This is the day-local version of Politis–Romano's own circular seam.
- **Joint symbols (A1-S8).** The resampling unit is the calendar date. A block over minutes [o, o+L) of date d takes those minutes from every symbol on d, so the BTC/ETH dependence is preserved.
  - Test: with a common BTC/ETH component (ρ ≈ 0.8), the joint bootstrap SE is more than 1.15× the SE obtained by treating the symbol-days as independent.
- **Fast path.**
  - Every statistic is a function of column sums (count, Σx, Σx², per strategy), and of the per-block outer products for studentizing.
  - Each block is summed in O(1) from day-local prefix sums, so the work is O(B·N/b) and no B×N index matrix is built.
  - Geometric lengths come from inversion of Exp(1) draws, which is exact.
  - A test checks that the explicit index generator, which uses the same random stream, gives identical sums.

## Block length
- **Politis–White (2004)** with the **Patton–Politis–White (2009)** correction, D_SB = 2ĝ(0)².
  - The settings are a flat-top lag window, K_N = max(5, ⌈√log10 N⌉), m_max = ⌈√N⌉ + K_N and the bound 2√(log10 N/N).
  - Autocovariances use only lag pairs within the same day.
  - b is clipped to [1, min(3√N, N/3, longest day)].
  - Verified that b grows with the AR(1) φ (0 → 1, then increasing for φ = 0.3, 0.6 and 0.9), and that it matches the AR(1) theoretical b = (2φ/(1−φ²))^{2/3}N^{1/3} within 35 %.
- **ΔSharpe:** b is chosen on the ΔPnL series (Σ over symbols per date-minute). Pass `block_length=` to freeze it.
- **Single Sharpe:** b is chosen on the PnL series.

## Intervals
- **Primary ΔSharpe interval:** a studentized paired block bootstrap (Ledoit & Wolf 2008). It is symmetric: `Δ̂ ± q_{0.95}(|t*|)·se`.
  - **Sample se:** the delta-method influence series z_t with kernel weights (1−1/b)^k within days. This is the population analogue of the stationary-bootstrap variance (Politis–Romano 1994): it is PSD, and it equals the i.i.d. variance when b = 1. For i.i.d. data it matches the Lo/Jobson–Korkie SE within 3 %.
  - **Replicate se\*:** `√Σ_j (c*·y_j)²/N`, summed over the resample's blocks, where y_j are the block column sums and c\* is the influence vector at the replicate's moments.
  - **p-values** (H1: Δ > 0): one-sided `(1+#{t* ≥ t̂})/(B+1)`, and two-sided Ledoit–Wolf.
- **Secondary intervals:** percentile and BCa.
  - **BCa acceleration:** a delete-one-unit jackknife over non-overlapping within-day blocks of length round(b) (Künsch 1989). A delete-one-day option exists. Single minutes are never used as units (unless b rounds to 1, where minutes *are* the blocks).
  - **Null-centred basic p-value:** `(1+#{Δ*−Δ̂ ≥ Δ̂})/(B+1)`.
- **Pairing:** both strategies use the same resampled indices in every replicate. `paired=False` exists only as a diagnostic. On series with correlation ≈ 0.995, the paired percentile CI is less than 0.2× the width of the unpaired one (test).
- **Identical series** give Δ CI = [0, 0] for all three intervals and p = 1.

## Mandatory day-level check (`daylevel.py`)
- Uses daily ΔPnL per date, as the mean per symbol-day on that date (BTC+ETH are never separate units).
- **Wilcoxon signed-rank:** one-sided, exact for n ≤ 50.
- **Day-cluster bootstrap:** resample dates with replacement, statistic = mean ΔPnL per symbol-day, percentile CI plus null-centred p-value.
- A Student-t CI is reported for reference.

## Multiplicity (`multiple.py`)
Holm (1979) step-down adjusted p-values for the ablation family. FWER ≤ α under any dependence.

## Validation results (Monte Carlo; MC SE of a 95 % coverage ≈ 0.7 pt at 1000 reps)
Run: `PYTHONPATH=python .venv/Scripts/python python/tests/test_stats_coverage.py 1000` (B = 999; the iid-bootstrap rows use 500 reps with B = 499). Nominal level 95 %, periods_per_year = 1.

| Case | b (mean) | percentile | BCa | studentized |
|---|---|---|---|---|
| i.i.d. normal, N = 1000 over 5 days | 1.02 | 95.4 | 95.1 | 95.0 |
| AR(1) φ=0.3, N = 2000/4 d, stationary bootstrap | 8.1 | 92.2 | 92.2 | 92.9 |
| AR(1) φ=0.3, i.i.d. bootstrap (b = 1) | 1 | 84.6 | 84.0 | 84.8 |
| AR(1) φ=0.5, stationary bootstrap | 13.8 | 91.8 | 91.6 | 92.6 |
| AR(1) φ=0.5, i.i.d. bootstrap (theory ≈ 74) | 1 | 72.8 | 74.0 | 73.8 |
| ΔSharpe paired, AR(1) φ=0.5, N = 2000/4 d | auto | 93.2 | 93.3 | **94.6** |
| ΔSharpe paired, AR(1) φ=0.5, N = 11280/8 d (250 reps) | auto | 93.6 | 93.6 | 93.6 |

The studentized interval is the closest to nominal under dependence, which supports making it primary. The block bootstrap still under-covers by about 2–3 points at N = 2000 with φ = 0.5 (a known finite-sample bias).

Day-level, daily Δ ~ N(μ, 1) i.i.d.:

| n dates | μ | cluster-CI cover | t-CI cover | Wilcoxon reject @5 % | cluster-p reject @5 % |
|---|---|---|---|---|---|
| 8 (2000 reps) | 0 | 88.5 | 94.9 | 3.6 (size) | **8.9 (size, anti-conservative)** |
| 8 (1000 reps) | 1 | 88.1 | 94.5 | 77.3 (power) | 89.6 |
| 16 (2000 reps) | 0 | 91.7 | 95.3 | 4.1 | 6.1 |

At n = 8 the day-cluster bootstrap is anti-conservative: the CI covers about 88 % and the test's size is about 9 %. Use the exact Wilcoxon p-value (size ≤ 5 %) as the day-level decision, and report the cluster CI and the t-CI only as descriptive.

## Timings (Ryzen AI 9 HX 370, B = 10,000, numpy 2.5.5)
Measured with other processes running, so these are upper bounds.

| Case | b | sharpe_ci | sharpe_diff_ci |
|---|---|---|---|
| 2 symbols × 8 dates × 1410 min (SPEC sample), AR(1) φ=0.3 | 15.8 (auto) | 0.8 s | – |
| same, i.i.d. data / forced b = 1 (worst case) | 1 | 3.7–4.2 s | 4.2–6.7 s |
| 20 days × 1440 min, single symbol | 1 / 2 / 5 / 10 | 6.2 / – / – / 1.7 s | 10.3 / 9.0 / 4.1 / 2.3 s |

The cost scales as B·N/b. The test suite (`test_stats_*.py`, 27 tests) runs in about 12 s.

## Known limitations
- Politis–White targets the variance of a mean. The Sharpe ratio is a smooth function of E[x] and E[x²], and its dependence is dominated by the mean, so the same b is used (as in Ledoit–Wolf 2008).
- With ~8 dates, the minute-level bootstrap relies on within-day dependence being short relative to a day. Between-day dependence (regimes) is not captured. This is why the day-level check is mandatory.
- At n = 8 the percentile day-cluster bootstrap under-covers (CI ≈ 88 %, size ≈ 9 %). The exact Wilcoxon test is the day-level decision rule.
- The Wilcoxon test is about the median/symmetry of daily Δ, not the mean.
- At n = 8 its smallest one-sided p-value is 1/256 ≈ 0.0039.

## Proposed text for docs/PROJECT.md §8
> **Statistics.** Sharpe is mean/std·√525600 over the concatenated 1-min net PnL changes of all test days. The Lo (2002) autocorrelation-adjusted figure and the per-day Sharpe are shown next to it.
>
> Uncertainty comes from a stationary block bootstrap (Politis–Romano 1994) with 10,000 seeded resamples. The mean block length comes from the Politis–White (2004) selector with the Patton–Politis–White (2009) correction.
>
> Blocks wrap circularly inside the date where they start, so they never span two days. BTC and ETH on the same date are resampled jointly (same minutes).
>
> The headline ΔSharpe (AS+ML − AS) interval is a **paired, studentized** block bootstrap (Ledoit–Wolf 2008): both strategies use the same resampled indices, and the block length is chosen on the ΔPnL series and then frozen. Percentile and BCa intervals are secondary. The BCa jackknife deletes within-day blocks, never single minutes.
>
> Because there are only 8 test dates, a day-level check is mandatory: a Wilcoxon signed-rank test and a day-cluster bootstrap on daily ΔPnL. Ablation p-values are Holm-adjusted.
>
> The machinery was validated on synthetic data with known truth:
> - i.i.d. normal: the bootstrap SE matches Lo's analytic SE, and coverage is ≈ 95 %;
> - AR(1): the block bootstrap covers close to nominal where the i.i.d. bootstrap under-covers;
> - the day-boundary property holds by construction;
> - a planted ΔSharpe is detected, and identical strategies give Δ CI = [0, 0].
> The coverage numbers are in python/mmml/stats/NOTES.md.

## Proposed decision-log rows
| Decision | Alternatives | Reasoning |
|---|---|---|
| Day-local circular stationary bootstrap, starts uniform over all minutes | truncate blocks at day end; per-day stratified resampling; global circular wrap | Keeps the uniform marginal and between-day variance, and never mixes days |
| Date is the resampling unit; symbols resampled jointly | symbol-days as independent units | BTC/ETH same-date PnL are correlated; treating them as independent understates the SE (test: >1.15×) |
| Primary ΔSharpe CI = studentized paired bootstrap (LW 2008), b from PW on ΔPnL, frozen | percentile/BCa as primary; HAC-only test | Studentized intervals are second-order accurate and LW's is the standard for Sharpe differences; percentile/BCa kept as secondary |
| Sample se uses the (1−1/b)^k kernel | Bartlett/QS HAC | Matches the variance the stationary bootstrap implies, so t̂ and t* are on the same footing; PSD |
| BCa jackknife over within-day blocks of round(b) | delete-one-minute; delete-one-day | Minutes ignore dependence; ~8 days are too few units for a stable acceleration |
| O(1) block sums from prefix sums | materialise B×N indices | 10k resamples of 16 symbol-days run in seconds instead of minutes; same random stream, tested equal |
| Mandatory Wilcoxon + day-cluster check | minute-level bootstrap only | With 8 dates, asymptotics of the minute-level bootstrap are not trusted alone |
| Holm for the ablation family | Bonferroni; BH-FDR | Controls FWER under arbitrary dependence (the ablations share data) and is uniformly more powerful than Bonferroni |
