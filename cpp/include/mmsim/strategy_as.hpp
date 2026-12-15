#pragma once
// Avellaneda-Stoikov baseline quoter, rolling-horizon form (SPEC §6), with the ML hook.
//
// Units. Prices are in ticks (doubles only inside the quote math; the output is integer
// ticks). Inventory q = position_lots / q_unit_lots, where q_unit is the order size
// (A1-N4). sigma^2 is the variance rate of the mid in ticks^2 per second, tau is in
// seconds, gamma in 1/(tick * q_unit) and k in 1/tick, so
//   r     = s - q * gamma * sigma^2 * tau + alpha * signal_ticks            (ML hook)
//   delta = gamma * sigma^2 * tau + (2/gamma) * ln(1 + gamma/k)              (total spread)
//   bid   = floor(r - delta/2 - extra [- beta*|signal| if signal < 0])
//   ask   = ceil (r + delta/2 + extra [+ beta*|signal| if signal > 0])
// clamped so that neither quote crosses the exchange touch (bid <= best_ask - 1,
// ask >= best_bid + 1) and bid < ask. gamma -> 0 gives the risk-neutral limit
// r = s, delta = 2/k.
//
// Pieces (all fixed-size, no allocation after construction):
// * SigmaEwma: debiased EWMA of squared mid changes per second, on local-time mid samples
//   (a sample after a gap or an invalid book restarts the return chain).
// * KCalibrator: lambda(d) = A * exp(-k d) fitted on the day's warm-up market trade
//   prints' distance to mid (half-tick bins, OLS of ln N(dist >= d) on d).
// * TouchMedian: median L1 size over the warm-up samples, for the A1-N4 size cap.
// * AsStrategy: quote targets, requote rule, inventory hard limit.
#include <cstdint>
#include <vector>

#include "mmsim/types.hpp"

namespace mmsim {

// Fill-quality gate (SPEC §6): quote a side only while the predicted net result of a fill there
// is good enough. Off by default, and then nothing changes.
struct FillGateConfig {
    bool on = false;
    double min_net_bp = 0.0;     // withdraw a side when its prediction is below this
    double hysteresis_bp = 0.0;  // ... and quote it again only at min_net_bp + hysteresis_bp or above
    double reduce_frac = 0.5;    // when |q| > reduce_frac * q_max, the side that reduces |q| is never withdrawn
};

struct AsConfig {
    double gamma = 0.001;            // risk aversion, 1/(tick * q_unit)
    double tau_s = 10.0;             // rolling horizon (s)
    double sigma_half_life_s = 60.0; // EWMA half-life of the variance rate
    double k_default = 1.0;          // 1/tick, used when calibration is off or fails
    bool calibrate_k = true;
    double k_min = 0.01, k_max = 50.0;
    std::uint64_t k_min_count = 20;  // a depth bin enters the fit only with >= this many prints
    double k_fit_max_ticks = 20.0;   // fit only depths d <= this (the range where we quote)
    double requote_ticks = 1.0;      // replace when the target moves >= this
    Ts max_quote_age_us = 5'000'000; // ... or when the order is this old
    double order_notional = 1000.0;  // quote currency per order (A1-N4)
    double touch_cap_frac = 0.05;    // order size <= this * median touch qty (A1-N4)
    double q_max_units = 5.0;        // |position| <= q_max_units * q_unit (hard limit)
    double alpha = 0.0;              // ML: r' = r + alpha * signal_ticks
    double beta = 0.0;               // ML spread skew: widen the side the signal points against
    double extra_half_spread_ticks = 0.0;  // fill-matched control: widen both sides
    FillGateConfig gate;
};

// Debiased EWMA of the mid variance rate (ticks^2 / s).
class SigmaEwma {
public:
    explicit SigmaEwma(double half_life_s = 60.0) noexcept : hl_s_(half_life_s) {}
    void reset() noexcept { s_ = w_ = 0; have_prev_ = false; n_ = 0; }
    // Mid sample at local time t (us). valid = false (empty side, crossed, gap) breaks the
    // return chain.
    void on_sample(Ts t, double mid_ticks, bool valid) noexcept;
    [[nodiscard]] bool ready() const noexcept { return w_ > 0; }
    [[nodiscard]] double var_per_s() const noexcept { return w_ > 0 ? s_ / w_ : 0.0; }
    [[nodiscard]] std::uint64_t n_returns() const noexcept { return n_; }

private:
    double hl_s_;
    double s_ = 0, w_ = 0;
    double prev_mid_ = 0;
    Ts prev_t_ = 0;
    bool have_prev_ = false;
    std::uint64_t n_ = 0;
};

// Arrival-rate fit lambda(d) = A exp(-k d), d = |trade px - mid| in ticks.
struct KFit {
    double k = 0;       // 1/tick
    double a_per_s = 0; // A, prints per second at d = 0
    int points = 0;     // depth bins used
    std::uint64_t n_prints = 0;
    bool ok = false;
};

class KCalibrator {
public:
    static constexpr int kBins = 256;  // half-tick bins; the last one collects the tail
    void reset() noexcept;
    void add(Px trade_px, double mid_ticks) noexcept;
    // duration_s = length of the observation window; bins with d > max_ticks are not fitted
    // (they still count in N(dist >= d) of the bins below).
    [[nodiscard]] KFit fit(double duration_s, std::uint64_t min_count, double max_ticks = 1e9) const noexcept;
    [[nodiscard]] std::uint64_t count() const noexcept { return n_; }

private:
    std::uint64_t bins_[kBins] = {};
    std::uint64_t n_ = 0;
};

// Median of up to `capacity` samples (storage reserved once; extra samples are dropped).
class TouchMedian {
public:
    explicit TouchMedian(std::size_t capacity = 40'000) { v_.reserve(capacity); }
    void reset() noexcept { v_.clear(); }
    void add(Qty q) noexcept {
        if (v_.size() < v_.capacity()) v_.push_back(q);
    }
    [[nodiscard]] std::size_t size() const noexcept { return v_.size(); }
    // Partially sorts the samples; call once at the end of the warm-up.
    [[nodiscard]] double median() noexcept;

private:
    std::vector<Qty> v_;
};

// A1-N4: fixed notional, capped at cap_frac * median touch qty, at least 1 lot.
[[nodiscard]] Qty as_order_size(double notional, double mid_ticks, double tick_size, double lot_size,
                                double median_touch_lots, double cap_frac) noexcept;

struct QuoteTarget {
    double r = 0;            // reservation price (ticks)
    double half_spread = 0;  // delta / 2 + extra (ticks)
    Px bid = 0, ask = 0;
    bool bid_on = false, ask_on = false;
};

struct FillGateStats {
    std::uint64_t predicted = 0;         // decisions with a fresh prediction
    std::uint64_t withheld[2] = {0, 0};  // of these, the ones that withdrew the bid, the ask
    std::uint64_t overrides = 0;         // a side kept only because it reduces the inventory
    std::uint64_t flips = 0;             // changes of either side's state
};

// State of the gate for both sides. Without a fresh prediction the side is quoted as in plain
// AS, and its state returns to open.
class FillGate {
public:
    explicit FillGate(const FillGateConfig& c = {}) noexcept : c_(c) {}

    void no_prediction() noexcept { open_[0] = open_[1] = true; }

    // May this side (0 = bid, 1 = ask) be quoted, given its prediction in bp?
    [[nodiscard]] bool allow(int side, double net_bp, Qty position, Qty q_max) noexcept {
        const bool was = open_[side];
        const bool now = net_bp >= (was ? c_.min_net_bp : c_.min_net_bp + c_.hysteresis_bp);
        if (now != was) ++stats.flips;
        open_[side] = now;
        if (now) return true;
        const double reducing = static_cast<double>(side == 0 ? -position : position);
        if (reducing > c_.reduce_frac * static_cast<double>(q_max)) {
            ++stats.overrides;
            return true;
        }
        ++stats.withheld[side];
        return false;
    }

    FillGateStats stats;

private:
    FillGateConfig c_;
    bool open_[2] = {true, true};
};

enum class SideAction : std::uint8_t { None = 0, Keep, Cancel, Replace, Place };

class AsStrategy {
public:
    explicit AsStrategy(const AsConfig& cfg = {}) noexcept : cfg_(cfg), k_(cfg.k_default) { set_order_size(1); }

    // Per-day parameters, fixed at the end of the warm-up.
    void set_k(double k) noexcept { k_ = k; }
    void set_order_size(Qty lots) noexcept;
    [[nodiscard]] double k() const noexcept { return k_; }
    [[nodiscard]] Qty order_size() const noexcept { return size_; }
    [[nodiscard]] Qty q_max_lots() const noexcept { return q_max_; }
    [[nodiscard]] const AsConfig& config() const noexcept { return cfg_; }
    void set_extra_half_spread(double ticks) noexcept { cfg_.extra_half_spread_ticks = ticks; }
    void set_quote_params(double gamma, double requote_ticks, double extra_ticks) noexcept {
        cfg_.gamma = gamma;
        cfg_.requote_ticks = requote_ticks;
        cfg_.extra_half_spread_ticks = extra_ticks;
    }

    // Total AS spread delta (ticks) for variance rate var_per_s (ticks^2/s).
    [[nodiscard]] double total_spread(double var_per_s) const noexcept;

    // Quote target given the mid, the exchange touch, our position (lots) and the latest
    // visible signal (predicted mid move in ticks; 0 without a model). A side is off when
    // a fill of one more order would break |q| <= q_max (it would increase exposure).
    [[nodiscard]] QuoteTarget target(double mid_ticks, Px best_bid, Px best_ask, double var_per_s, Qty position,
                                     double signal_ticks) const noexcept;

    // What to do with one side: has_live/live_px/live_ts describe our working order.
    [[nodiscard]] SideAction side_action(bool want, Px target_px, bool has_live, Px live_px, Ts live_ts,
                                         Ts now) const noexcept;

private:
    AsConfig cfg_;
    double k_ = 1.0;
    Qty size_ = 1;
    Qty q_max_ = 5;
};

}  // namespace mmsim
