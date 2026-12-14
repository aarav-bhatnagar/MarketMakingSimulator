#include "mmsim/features.hpp"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <limits>
#include <numbers>
#include <numeric>

namespace mmsim {

namespace {
constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr std::int64_t kUsPerDay = 86'400'000'000;

// ceil(a / b) for a >= 0, b > 0.
constexpr std::int64_t ceil_div(std::int64_t a, std::int64_t b) noexcept { return (a + b - 1) / b; }
// Non-negative remainder (bucket indices can be negative for timestamps near 0 in tests).
constexpr std::size_t pmod(std::int64_t a, std::int64_t n) noexcept {
    const std::int64_t r = a % n;
    return static_cast<std::size_t>(r < 0 ? r + n : r);
}

double ratio_or_zero(std::int64_t num, std::int64_t den) noexcept {
    return den != 0 ? static_cast<double>(num) / static_cast<double>(den) : 0.0;
}
}  // namespace

void FeatureEngine::Bucket::add(const Bucket& o) noexcept {
    ofi_e += o.ofi_e;
    ofi_depth += o.ofi_depth;
    ofi_n += o.ofi_n;
    buy_vol += o.buy_vol;
    sell_vol += o.sell_vol;
    n_trades += o.n_trades;
}

void FeatureEngine::Bucket::sub(const Bucket& o) noexcept {
    ofi_e -= o.ofi_e;
    ofi_depth -= o.ofi_depth;
    ofi_n -= o.ofi_n;
    buy_vol -= o.buy_vol;
    sell_vol -= o.sell_vol;
    n_trades -= o.n_trades;
}

std::string_view FeatureEngine::check_config(const FeatureConfig& cfg) noexcept {
    if (cfg.grid_ms <= 0) return "grid_ms must be positive";
    if (1000 % cfg.grid_ms != 0) return "grid_ms must divide 1000 (return windows are whole seconds)";
    if (!(cfg.rv_half_life_s > 0.0) || !std::isfinite(cfg.rv_half_life_s)) return "rv_half_life_s must be > 0";
    if (!(cfg.tick_size > 0.0) || !std::isfinite(cfg.tick_size)) return "tick_size must be > 0";
    return {};
}

FeatureEngine::FeatureEngine(const FeatureConfig& cfg, int book_window_ticks) : cfg_(cfg), book_(book_window_ticks) {
    assert(check_config(cfg_).empty());
    if (!check_config(cfg_).empty()) cfg_ = FeatureConfig{};
    const int bucket_ms = std::gcd(cfg_.grid_ms, 100);
    grid_us_ = std::int64_t{cfg_.grid_ms} * 1000;
    bucket_us_ = std::int64_t{bucket_ms} * 1000;
    for (std::size_t i = 0; i < kWindowsMs.size(); ++i) win_buckets_[i] = kWindowsMs[i] / bucket_ms;
    ring_n_ = kMaxLookbackMs / bucket_ms;
    ring_.assign(static_cast<std::size_t>(ring_n_), Bucket{});

    const std::int64_t lags_ms[3] = {1000, 5000, 30000};
    for (std::size_t i = 0; i < 3; ++i) ret_lag_[i] = lags_ms[i] / cfg_.grid_ms;
    hist_n_ = ret_lag_[2] + 1;
    mid_hist_.assign(static_cast<std::size_t>(hist_n_), 0);

    rv_lambda_ = std::pow(0.5, static_cast<double>(cfg_.grid_ms) / (1000.0 * cfg_.rv_half_life_s));
    rv_scale_ = 1000.0 / static_cast<double>(cfg_.grid_ms);
    snapshot_ts_.reserve(64);
    gaps_.reserve(64);
    reset();
}

void FeatureEngine::reset() noexcept {
    std::fill(ring_.begin(), ring_.end(), Bucket{});
    win_sum_.fill(Bucket{});
    cur_bucket_ = 0;
    have_bucket_ = false;
    std::fill(mid_hist_.begin(), mid_hist_.end(), 0);
    sample_idx_ = 0;
    rv_s_ = 0.0;
    rv_w_ = 0.0;
    ofi_have_prev_ = false;
    book_.reset();
    book_started_ = false;
    started_ = false;
    last_was_batch_last_ = true;
    next_ts_ = 0;
    last_ts_ = 0;
    prev_snapshot_blocks_ = 0;
    snapshot_ts_.clear();
    gaps_.clear();
    last_nonsnap_book_ts_ = -1;
    block_is_midday_ = false;
    block_has_dup_ = false;
    stats_ = FeatureStats{};
}

void FeatureEngine::clear_windows() noexcept {
    std::fill(ring_.begin(), ring_.end(), Bucket{});
    win_sum_.fill(Bucket{});
    std::fill(mid_hist_.begin(), mid_hist_.end(), 0);
    rv_s_ = 0.0;
    rv_w_ = 0.0;
    ofi_have_prev_ = false;
    ++stats_.window_resets;
}

std::vector<Ts> FeatureEngine::reset_refill_end_ts() const {
    std::vector<Ts> out;
    for (const auto& g : gaps_)
        out.push_back(ceil_div(g.second + std::int64_t{kMaxLookbackMs} * 1000, grid_us_) * grid_us_);
    return out;
}

std::uint64_t FeatureEngine::apply_gap_mask(std::span<double> rows) noexcept {
    std::uint64_t changed = 0;
    const std::size_t n = rows.size() / kNumCols;
    std::size_t g = 0;
    for (std::size_t r = 0; r < n && g < gaps_.size(); ++r) {
        double* row = rows.data() + r * kNumCols;
        const Ts t = static_cast<Ts>(row[kColTs]);
        while (g < gaps_.size() && gaps_[g].second <= t) ++g;
        if (g < gaps_.size() && gaps_[g].first < t && t < gaps_[g].second && row[kColValid] != 0.0) {
            row[kColValid] = 0.0;
            ++changed;
        }
    }
    stats_.rows_masked_by_gap += changed;
    return changed;
}

Ts FeatureEngine::warmup_end_ts() const noexcept {
    if (stats_.first_book_ts_us < 0) return -1;
    return ceil_div(stats_.first_book_ts_us + std::int64_t{kMaxLookbackMs} * 1000, grid_us_) * grid_us_;
}

void FeatureEngine::advance_bucket(std::int64_t k) noexcept {
    if (!have_bucket_ || k - cur_bucket_ >= ring_n_) {
        // First bucket, or a gap longer than the longest window: everything has expired.
        if (have_bucket_) ++stats_.bucket_gap_resets;
        std::fill(ring_.begin(), ring_.end(), Bucket{});
        win_sum_.fill(Bucket{});
        cur_bucket_ = k;
        have_bucket_ = true;
        return;
    }
    while (cur_bucket_ < k) {
        ++cur_bucket_;
        // Bucket (cur - n_w) leaves window w. It is still in the ring because n_w <= ring_n_.
        for (std::size_t w = 0; w < win_sum_.size(); ++w) {
            const std::int64_t leaving = cur_bucket_ - win_buckets_[w];
            win_sum_[w].sub(ring_[pmod(leaving, ring_n_)]);
        }
        ring_[pmod(cur_bucket_, ring_n_)] = Bucket{};
    }
}

FeatureEngine::Bucket& FeatureEngine::current_bucket() noexcept { return ring_[pmod(cur_bucket_, ring_n_)]; }

void FeatureEngine::add_to_windows(const Bucket& delta) noexcept {
    current_bucket().add(delta);
    for (Bucket& s : win_sum_) s.add(delta);
}

void FeatureEngine::on_book_batch_end(const Event& e) noexcept {
    const Px b = book_.best_bid(), a = book_.best_ask();
    if (b == kNoBid || a == kNoAsk) {
        ofi_have_prev_ = false;
        return;
    }
    const Qty qb = book_.best_bid_qty(), qa = book_.best_ask_qty();
    if (ofi_have_prev_ && !e.is_snapshot()) {
        Qty ofi = 0;
        if (b >= prev_b_) ofi += qb;
        if (b <= prev_b_) ofi -= prev_qb_;
        if (a <= prev_a_) ofi -= qa;
        if (a >= prev_a_) ofi += prev_qa_;
        Bucket d;
        d.ofi_e = ofi;
        d.ofi_depth = qb + qa;
        d.ofi_n = 1;
        add_to_windows(d);
        ++stats_.ofi_updates;
    }
    // A snapshot batch end sets a fresh baseline: no increment across a reset.
    ofi_have_prev_ = true;
    prev_b_ = b;
    prev_a_ = a;
    prev_qb_ = qb;
    prev_qa_ = qa;
}

void FeatureEngine::apply(const Event& e) noexcept {
    ++stats_.events;
    const Ts ts = e.local_ts_us;
    if (!started_) {
        started_ = true;
        next_ts_ = ceil_div(ts, grid_us_) * grid_us_;
    } else if (ts < last_ts_) {
        ++stats_.ts_backwards;
    }
    last_ts_ = ts;
    last_was_batch_last_ = e.is_batch_last();
    advance_bucket(ceil_div(ts, bucket_us_));

    if (e.is_book()) {
        if (e.is_snapshot()) {
            ofi_have_prev_ = false;
            if (!book_.in_snapshot()) {
                // First row of a new snapshot block: clear all windowed state.
                clear_windows();
                block_has_dup_ = false;
                block_is_midday_ = book_started_;
                if (block_is_midday_ && gaps_.size() < gaps_.capacity())  // never reallocates
                    gaps_.emplace_back(last_nonsnap_book_ts_ >= 0 ? last_nonsnap_book_ts_ : ts, ts);
            } else if (e.side <= 1 && book_.qty_at(static_cast<Side>(e.side), e.price_ticks) != 0) {
                ++stats_.dup_snapshot_rows;
                if (!block_has_dup_) {
                    block_has_dup_ = true;
                    ++stats_.dup_snapshot_blocks;
                }
            }
            if (block_is_midday_ && !gaps_.empty()) gaps_.back().second = ts;
            if (!book_started_) {
                book_started_ = true;
                stats_.first_book_ts_us = ts;
            }
        } else {
            last_nonsnap_book_ts_ = ts;
        }
        book_.apply(e);
        const std::uint64_t blocks = book_.stats().snapshot_blocks;
        if (blocks != prev_snapshot_blocks_) {
            prev_snapshot_blocks_ = blocks;
            ++stats_.snapshot_blocks;
            if (snapshot_ts_.size() < snapshot_ts_.capacity()) snapshot_ts_.push_back(ts);  // never reallocates
        }
        if (e.is_batch_last()) on_book_batch_end(e);
    } else if (e.is_trade()) {
        if (!book_started_) {
            ++stats_.trades_skipped_pre_book;
            return;
        }
        Bucket d;
        if (e.side == static_cast<std::uint8_t>(Aggressor::Buy))
            d.buy_vol = e.qty_lots;
        else
            d.sell_vol = e.qty_lots;
        d.n_trades = 1;
        add_to_windows(d);
    }
}

void FeatureEngine::sample(double* out) noexcept {
    const Ts t = next_ts_;
    next_ts_ += grid_us_;
    ++stats_.samples;
    if (!last_was_batch_last_) ++stats_.samples_mid_batch;
    advance_bucket(t / bucket_us_);  // t is a multiple of the bucket width

    for (int c = 0; c < kNumCols; ++c) out[c] = kNaN;
    out[kColTs] = static_cast<double>(t);

    // --- book state ---
    const Px b = book_.best_bid(), a = book_.best_ask();
    const bool two_sided = b != kNoBid && a != kNoAsk;
    const bool valid = two_sided && b < a;
    std::int64_t s = 0;
    out[kColValid] = valid ? 1.0 : 0.0;
    if (two_sided) {
        s = std::int64_t{b} + std::int64_t{a};
        out[kColMid] = static_cast<double>(s) * 0.5 * cfg_.tick_size;
        const Qty qb = book_.best_bid_qty(), qa = book_.best_ask_qty();
        for (std::size_t i = 0; i < kObiLevels.size(); ++i) {
            const Qty db = book_.depth_qty(Side::Bid, kObiLevels[i]);
            const Qty da = book_.depth_qty(Side::Ask, kObiLevels[i]);
            out[kColObi1 + static_cast<int>(i)] = ratio_or_zero(db - da, db + da);
        }
        const std::int64_t spread = std::int64_t{a} - std::int64_t{b};
        out[kColMicroMinusMid] = static_cast<double>(spread) * static_cast<double>(qb - qa) /
                                 (2.0 * static_cast<double>(qa + qb));
        out[kColSpread] = static_cast<double>(spread);
    }
    if (valid) ++stats_.valid_samples;

    // --- windowed flow ---
    const Bucket& w100 = win_sum_[0];
    const Bucket& w1 = win_sum_[1];
    const Bucket& w5 = win_sum_[2];
    const Bucket& w30 = win_sum_[3];
    auto ofi = [](const Bucket& w) {
        return w.ofi_depth != 0 ? 2.0 * static_cast<double>(w.ofi_n) * static_cast<double>(w.ofi_e) /
                                      static_cast<double>(w.ofi_depth)
                                : 0.0;
    };
    out[kColOfi100ms] = ofi(w100);
    out[kColOfi1s] = ofi(w1);
    out[kColOfi5s] = ofi(w5);
    out[kColTfi1s] = ratio_or_zero(w1.buy_vol - w1.sell_vol, w1.buy_vol + w1.sell_vol);
    out[kColTfi5s] = ratio_or_zero(w5.buy_vol - w5.sell_vol, w5.buy_vol + w5.sell_vol);
    out[kColTfi30s] = ratio_or_zero(w30.buy_vol - w30.sell_vol, w30.buy_vol + w30.sell_vol);
    out[kColTradeCount1s] = static_cast<double>(w1.n_trades);
    out[kColTradeVol1s] = static_cast<double>(w1.buy_vol + w1.sell_vol);
    out[kColTradeCount5s] = static_cast<double>(w5.n_trades);
    out[kColTradeVol5s] = static_cast<double>(w5.buy_vol + w5.sell_vol);

    // --- returns and realised vol (grid-sample mids) ---
    const std::int64_t cur = valid ? s : 0;
    const std::int64_t prev1 = sample_idx_ >= 1 ? mid_hist_[static_cast<std::size_t>((sample_idx_ - 1) % hist_n_)] : 0;
    if (cur != 0 && prev1 != 0) {
        const double r = std::log(static_cast<double>(cur) / static_cast<double>(prev1));
        rv_s_ = rv_lambda_ * rv_s_ + r * r;
        rv_w_ = rv_lambda_ * rv_w_ + 1.0;
    }
    if (rv_w_ > 0.0) out[kColRvEwma] = std::sqrt(rv_s_ / rv_w_ * rv_scale_);
    for (std::size_t i = 0; i < 3; ++i) {
        const std::int64_t lag = ret_lag_[i];
        if (cur == 0 || sample_idx_ < lag) continue;
        const std::int64_t past = mid_hist_[static_cast<std::size_t>((sample_idx_ - lag) % hist_n_)];
        if (past != 0) out[kColRet1s + static_cast<int>(i)] = std::log(static_cast<double>(cur) / static_cast<double>(past));
    }
    mid_hist_[static_cast<std::size_t>(sample_idx_ % hist_n_)] = cur;
    ++sample_idx_;

    // --- time of day (UTC) ---
    const double sec = static_cast<double>(t % kUsPerDay) / 1e6;
    const double ang = 2.0 * std::numbers::pi * sec / 86400.0;
    out[kColTodSin] = std::sin(ang);
    out[kColTodCos] = std::cos(ang);
}

std::vector<double> compute_features(std::span<const Event> events, const FeatureConfig& cfg) {
    FeatureEngine fe(cfg);
    std::vector<double> rows;
    auto sink = [&rows](const double* r) { rows.insert(rows.end(), r, r + kNumCols); };
    fe.process(events, sink);
    fe.finish(sink);
    return rows;
}

}  // namespace mmsim
