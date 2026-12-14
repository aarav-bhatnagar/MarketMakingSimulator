#pragma once
// Feature computation on the replayed L2 book and the trade flow (SPEC §6.1).
//
// One implementation, shared by featdump (feature matrix for training) and mmsim
// (online strategy). Python never recomputes features; python/mmml/features_ref.py is a
// slow independent re-implementation used only to test this one.
//
// Sampling
// --------
// Rows are taken on a fixed grid of local time, t = k * grid_ms (aligned to the Unix
// epoch, hence to UTC midnight). The row at t reflects the state after ALL events with
// local_ts <= t and nothing later. Because every row of a (local_ts, type) batch shares
// one local_ts, sampling only between events with different timestamps can never land
// mid-batch. Rows run from the first grid time >= the first event to the last grid
// time <= the last event.
//
// Feature definitions (all strictly backward-looking)
// ---------------------------------------------------
//   b, a     best bid / ask (ticks); qb, qa their sizes (lots); s = b + a (2 x mid, ticks)
//   mid      s / 2 * tick_size (quote currency); NaN if a side is empty
//   valid    1 if both sides are non-empty and b < a, else 0
//   obi_n    (sum bid qty of best n levels - same for asks) / (their sum)
//   microprice_minus_mid_ticks  (a - b)(qb - qa) / (2 (qa + qb))
//   spread_ticks  a - b
//   ofi_W    Cont-Kukanov-Stoikov order-flow imbalance, evaluated at every BOOK BATCH END
//            (not per row, so intra-batch transient states are ignored):
//              e = [b'>=b] qb' - [b'<=b] qb - [a'<=a] qa' + [a'>=a] qa
//            (primed = after the batch). Summed over batch ends with local_ts in
//            (t - W, t] and divided by the mean L1 depth (qb' + qa') / 2 over the same
//            batch ends: ofi_W = 2 n sum(e) / sum(qb' + qa'). 0 if no batch end in window.
//            A batch end only contributes if both sides are non-empty before and after.
//   tfi_W    (buy aggressor lots - sell aggressor lots) / (their sum) over trades with
//            local_ts in (t - W, t]; 0 if no trades.
//   trade_count_W, trade_vol_W   number of trade rows and their lots in (t - W, t]
//            (totals over the window, i.e. rate x window).
//   rv_ewma  sqrt of a debiased EWMA of squared grid-step mid log-returns, scaled to
//            per-second variance: S = l S + r^2, N = l N + 1, rv = sqrt(S / N * 1000/grid_ms),
//            l = 0.5^(grid_ms / (1000 * rv_half_life_s)). Updated only when this and the
//            previous grid sample are both valid. NaN before the first update.
//   ret_W    log(s_t / s_{t-W}) using the grid samples at t and t - W; NaN unless both are
//            valid.
//   tod_sin, tod_cos  sin/cos(2 pi * seconds since UTC midnight of t / 86400).
//
// Windows are exact: per-event contributions are accumulated in integer buckets of
// B = gcd(grid_ms, 100) ms (bucket k holds local_ts in (kB - B, kB]), and each window
// keeps an integer running sum over its last W/B buckets. Integer sums mean no drift and
// bit-exact agreement with an independent prefix-sum implementation.
//
// Snapshot resets and reconnect gaps (SPEC §5/§7, audit A1-S4)
// ---------------------------------------------------------------
//   * The book is rebuilt by OrderBook (a snapshot block clears it).
//   * Trades before the first snapshot row are skipped (no book exists yet).
//   * At the start of EVERY snapshot block all windowed state is cleared: the OFI and
//     trade-flow buckets and running sums, the mid history used by ret_W, the rv EWMA and
//     the OFI baseline. Windows refill from post-reset events only, so no feature ever
//     mixes the pre-gap (possibly stale) book with the new snapshot. After a mid-day reset,
//     ret_W is NaN for W, rv_ewma is NaN until two consecutive valid samples, and the
//     flow windows are partially filled for 30 s (see reset_refill_end_ts()).
//   * A gap runs from the last non-snapshot book row before a mid-day snapshot block to
//     the last row of that block: [gap_start, gap_end]. Gaps are recorded causally (when
//     the block arrives). Rows whose grid time lies strictly inside (gap_start, gap_end)
//     get valid = 0 by apply_gap_mask(), an OFFLINE post-pass (featdump only): it needs
//     the later snapshot to know the earlier rows were stale, so the mask is a data-hygiene
//     flag for training/labels, never an input the strategy could see in real time. The
//     streaming engine itself is strictly causal.
//   * Snapshot blocks containing a duplicate (side, px) row (two merged snapshots) are
//     counted in FeatureStats.
//
// Hot path: no heap allocation after construction, no exceptions, no virtual calls.

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include "mmsim/order_book.hpp"
#include "mmsim/types.hpp"

namespace mmsim {

inline constexpr int kFeatureVersion = 1;

// Column layout of a feature row (the featdump .npy contract). Do not reorder.
enum Col : int {
    kColTs = 0,
    kColMid,
    kColValid,
    kColObi1,
    kColObi3,
    kColObi5,
    kColObi10,
    kColMicroMinusMid,
    kColSpread,
    kColOfi100ms,
    kColOfi1s,
    kColOfi5s,
    kColTfi1s,
    kColTfi5s,
    kColTfi30s,
    kColTradeCount1s,
    kColTradeVol1s,
    kColTradeCount5s,
    kColTradeVol5s,
    kColRvEwma,
    kColRet1s,
    kColRet5s,
    kColRet30s,
    kColTodSin,
    kColTodCos,
    kNumCols
};

inline constexpr std::array<std::string_view, kNumCols> kColumnNames = {
    "ts_us",          "mid",           "valid",          "obi_1",          "obi_3",
    "obi_5",          "obi_10",        "microprice_minus_mid_ticks",       "spread_ticks",
    "ofi_100ms",      "ofi_1s",        "ofi_5s",         "tfi_1s",         "tfi_5s",
    "tfi_30s",        "trade_count_1s", "trade_vol_1s",  "trade_count_5s", "trade_vol_5s",
    "rv_ewma",        "ret_1s",        "ret_5s",         "ret_30s",        "tod_sin",
    "tod_cos"};

struct FeatureConfig {
    int grid_ms = 100;            // must divide 1000 (return windows are whole seconds)
    double rv_half_life_s = 30.0;
    double tick_size = 1.0;       // only used to express "mid" in quote currency
};

struct FeatureStats {
    std::uint64_t events = 0;
    std::uint64_t samples = 0;
    std::uint64_t valid_samples = 0;
    std::uint64_t trades_skipped_pre_book = 0;  // trades before the first snapshot row
    std::uint64_t snapshot_blocks = 0;          // incl. the opening snapshot
    std::uint64_t ofi_updates = 0;              // book batch ends that contributed to OFI
    std::uint64_t samples_mid_batch = 0;        // must stay 0 (sanity)
    std::uint64_t ts_backwards = 0;             // events with local_ts < previous (must be 0)
    std::uint64_t bucket_gap_resets = 0;        // time gaps longer than the longest window
    std::uint64_t window_resets = 0;            // windowed state cleared at a snapshot block start
    std::uint64_t dup_snapshot_rows = 0;        // snapshot rows repeating a (side, px) of the same block
    std::uint64_t dup_snapshot_blocks = 0;      // blocks with >= 1 such row
    std::uint64_t rows_masked_by_gap = 0;       // set by apply_gap_mask()
    Ts first_book_ts_us = -1;                   // local_ts of the first snapshot row
};

class FeatureEngine {
public:
    // Window lengths (ms). 100 ms: OFI; 1 s / 5 s: OFI and trades; 30 s: trades.
    static constexpr std::array<int, 4> kWindowsMs = {100, 1000, 5000, 30000};
    static constexpr int kMaxLookbackMs = 30000;
    static constexpr std::array<int, 4> kObiLevels = {1, 3, 5, 10};

    // Returns an empty string if the config is usable, else the reason.
    [[nodiscard]] static std::string_view check_config(const FeatureConfig& cfg) noexcept;

    // cfg must pass check_config (asserted in debug; otherwise grid_ms falls back to 100).
    explicit FeatureEngine(const FeatureConfig& cfg = {}, int book_window_ticks = OrderBook::kDefaultWindow);

    // Clears all state for a new day (keeps allocations).
    void reset() noexcept;

    // --- streaming API ---------------------------------------------------------------
    // Feed events in file order:
    //     for e: { while (fe.sample_due(e.local_ts_us)) fe.sample(row); fe.apply(e); }
    //     while (fe.sample_due_at_end()) fe.sample(row);
    // or use process()/finish() below.
    [[nodiscard]] bool sample_due(Ts next_event_ts) const noexcept { return started_ && next_ts_ < next_event_ts; }
    [[nodiscard]] bool sample_due_at_end() const noexcept { return started_ && next_ts_ <= last_ts_; }
    [[nodiscard]] Ts next_sample_ts() const noexcept { return next_ts_; }
    void apply(const Event& e) noexcept;
    // Writes the row for next_sample_ts() into out[0..kNumCols) and advances the grid.
    void sample(double* out) noexcept;

    // Convenience: sink(const double* row) is called for every completed row.
    template <class Sink>
    void process(std::span<const Event> events, Sink&& sink) {
        double row[kNumCols];
        for (const Event& e : events) {
            while (sample_due(e.local_ts_us)) {
                sample(row);
                sink(static_cast<const double*>(row));
            }
            apply(e);
        }
    }
    template <class Sink>
    void finish(Sink&& sink) {
        double row[kNumCols];
        while (sample_due_at_end()) {
            sample(row);
            sink(static_cast<const double*>(row));
        }
    }

    [[nodiscard]] const OrderBook& book() const noexcept { return book_; }
    [[nodiscard]] const FeatureStats& stats() const noexcept { return stats_; }
    [[nodiscard]] const FeatureConfig& config() const noexcept { return cfg_; }
    // Local timestamps of every snapshot block start (opening snapshot included).
    [[nodiscard]] const std::vector<Ts>& snapshot_block_ts() const noexcept { return snapshot_ts_; }
    // First grid time at which every lookback window lies after the first snapshot row:
    // ceil_to_grid(first_book_ts + 30 s). -1 if no book yet.
    [[nodiscard]] Ts warmup_end_ts() const noexcept;
    // Reconnect gaps [start, end] (local_ts us), one per mid-day snapshot block.
    [[nodiscard]] const std::vector<std::pair<Ts, Ts>>& gaps() const noexcept { return gaps_; }
    // For each mid-day reset: gap end + 30 s rounded up to the grid (windows full again).
    [[nodiscard]] std::vector<Ts> reset_refill_end_ts() const;
    // Offline post-pass: valid = 0 for rows (row-major, kNumCols wide) with ts strictly inside
    // a gap. Returns the number of rows changed from 1 to 0 and adds it to stats().
    std::uint64_t apply_gap_mask(std::span<double> rows) noexcept;

private:
    struct Bucket {
        std::int64_t ofi_e = 0;       // sum of OFI increments (lots)
        std::int64_t ofi_depth = 0;   // sum of (qb + qa) after each contributing batch end
        std::int64_t ofi_n = 0;       // contributing batch ends
        std::int64_t buy_vol = 0;     // buy-aggressor lots
        std::int64_t sell_vol = 0;    // sell-aggressor lots
        std::int64_t n_trades = 0;
        void add(const Bucket& o) noexcept;
        void sub(const Bucket& o) noexcept;
    };

    void advance_bucket(std::int64_t k) noexcept;
    Bucket& current_bucket() noexcept;
    void add_to_windows(const Bucket& delta) noexcept;
    void on_book_batch_end(const Event& e) noexcept;
    void clear_windows() noexcept;

    FeatureConfig cfg_;
    std::int64_t grid_us_ = 100'000;
    std::int64_t bucket_us_ = 100'000;
    std::array<std::int64_t, kWindowsMs.size()> win_buckets_{};  // window length in buckets
    std::int64_t ring_n_ = 0;                                  // = longest window in buckets
    std::vector<Bucket> ring_;
    std::array<Bucket, kWindowsMs.size()> win_sum_{};
    std::int64_t cur_bucket_ = 0;
    bool have_bucket_ = false;

    // mid history (s = b + a in ticks) at grid samples for returns; ring of past samples.
    std::vector<std::int64_t> mid_hist_;  // 0 = invalid sample
    std::int64_t hist_n_ = 0;
    std::int64_t sample_idx_ = 0;
    std::array<std::int64_t, 3> ret_lag_{};  // lags in samples for 1 s / 5 s / 30 s

    // rv EWMA
    double rv_lambda_ = 0.0;
    double rv_s_ = 0.0;
    double rv_w_ = 0.0;
    double rv_scale_ = 10.0;  // 1000 / grid_ms

    // OFI baseline
    bool ofi_have_prev_ = false;
    Px prev_b_ = 0, prev_a_ = 0;
    Qty prev_qb_ = 0, prev_qa_ = 0;

    OrderBook book_;
    bool book_started_ = false;
    bool started_ = false;
    bool last_was_batch_last_ = true;
    Ts next_ts_ = 0;
    Ts last_ts_ = 0;
    std::uint64_t prev_snapshot_blocks_ = 0;
    std::vector<Ts> snapshot_ts_;
    std::vector<std::pair<Ts, Ts>> gaps_;
    Ts last_nonsnap_book_ts_ = -1;
    bool block_is_midday_ = false;
    bool block_has_dup_ = false;
    FeatureStats stats_;
};

// Convenience for tests/tools: runs a whole event sequence and returns rows (row-major).
// Strictly causal: does NOT apply the offline gap mask.
[[nodiscard]] std::vector<double> compute_features(std::span<const Event> events, const FeatureConfig& cfg = {});

}  // namespace mmsim
