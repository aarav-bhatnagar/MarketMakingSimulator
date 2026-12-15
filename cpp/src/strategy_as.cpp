#include "mmsim/strategy_as.hpp"

#include <algorithm>
#include <cmath>

namespace mmsim {

void SigmaEwma::on_sample(Ts t, double mid_ticks, bool valid) noexcept {
    if (!valid || !std::isfinite(mid_ticks)) {
        have_prev_ = false;
        return;
    }
    if (have_prev_ && t > prev_t_) {
        const double dt = static_cast<double>(t - prev_t_) * 1e-6;
        const double r = mid_ticks - prev_mid_;
        const double lam = std::exp2(-dt / hl_s_);
        s_ = lam * s_ + (1.0 - lam) * (r * r / dt);
        w_ = lam * w_ + (1.0 - lam);
        ++n_;
    }
    prev_mid_ = mid_ticks;
    prev_t_ = t;
    have_prev_ = true;
}

void KCalibrator::reset() noexcept {
    std::fill(std::begin(bins_), std::end(bins_), std::uint64_t{0});
    n_ = 0;
}

void KCalibrator::add(Px trade_px, double mid_ticks) noexcept {
    if (!std::isfinite(mid_ticks)) return;
    const double d2 = 2.0 * std::fabs(static_cast<double>(trade_px) - mid_ticks);  // half ticks
    const double b = std::floor(d2 + 0.5);
    const int i = b >= static_cast<double>(kBins - 1) ? kBins - 1 : static_cast<int>(b);
    ++bins_[i];
    ++n_;
}

KFit KCalibrator::fit(double duration_s, std::uint64_t min_count, double max_ticks) const noexcept {
    KFit f;
    f.n_prints = n_;
    if (n_ == 0 || duration_s <= 0) return f;
    // N(dist >= d_i) for every bin; regress ln N on d over bins that hold prints and
    // have at least min_count prints at or beyond them (the tail bin is excluded).
    std::uint64_t ge = 0;
    double sx = 0, sy = 0, sxx = 0, sxy = 0;
    int m = 0;
    for (int i = kBins - 1; i >= 0; --i) {
        ge += bins_[i];
        const double x = 0.5 * i;
        if (i == kBins - 1 || bins_[i] == 0 || ge < min_count || x > max_ticks) continue;
        const double y = std::log(static_cast<double>(ge));
        sx += x;
        sy += y;
        sxx += x * x;
        sxy += x * y;
        ++m;
    }
    f.points = m;
    if (m < 2) return f;
    const double den = m * sxx - sx * sx;
    if (den <= 0) return f;
    const double slope = (m * sxy - sx * sy) / den;
    const double icpt = (sy - slope * sx) / m;
    f.k = -slope;
    f.a_per_s = std::exp(icpt) / duration_s;
    f.ok = f.k > 0 && std::isfinite(f.k);
    return f;
}

double TouchMedian::median() noexcept {
    if (v_.empty()) return 0.0;
    const auto mid = v_.begin() + static_cast<std::ptrdiff_t>(v_.size() / 2);
    std::nth_element(v_.begin(), mid, v_.end());
    const double hi = static_cast<double>(*mid);
    if (v_.size() % 2) return hi;
    const double lo = static_cast<double>(*std::max_element(v_.begin(), mid));
    return 0.5 * (lo + hi);
}

Qty as_order_size(double notional, double mid_ticks, double tick_size, double lot_size, double median_touch_lots,
                  double cap_frac) noexcept {
    const double lot_value = mid_ticks * tick_size * lot_size;
    double lots = lot_value > 0 ? std::floor(notional / lot_value) : 1.0;
    if (median_touch_lots > 0 && cap_frac > 0) lots = std::min(lots, std::floor(cap_frac * median_touch_lots));
    if (!(lots >= 1.0)) lots = 1.0;
    if (lots > 1e12) lots = 1e12;
    return static_cast<Qty>(lots);
}

void AsStrategy::set_order_size(Qty lots) noexcept {
    size_ = lots < 1 ? 1 : lots;
    const double qm = std::floor(cfg_.q_max_units * static_cast<double>(size_) + 0.5);
    q_max_ = qm < static_cast<double>(size_) ? size_ : static_cast<Qty>(qm);
}

double AsStrategy::total_spread(double var_per_s) const noexcept {
    const double g = cfg_.gamma;
    const double k = k_ > 0 ? k_ : cfg_.k_default;
    const double risk = g * var_per_s * cfg_.tau_s;
    const double liq = g > 1e-12 ? (2.0 / g) * std::log1p(g / k) : 2.0 / k;
    return risk + liq;
}

namespace {
constexpr double kPxLo = 1.0, kPxHi = 2.0e9;
Px to_px_floor(double x) noexcept { return static_cast<Px>(std::clamp(std::floor(x), kPxLo, kPxHi)); }
Px to_px_ceil(double x) noexcept { return static_cast<Px>(std::clamp(std::ceil(x), kPxLo, kPxHi)); }
}  // namespace

QuoteTarget AsStrategy::target(double mid_ticks, Px best_bid, Px best_ask, double var_per_s, Qty position,
                               double signal_ticks) const noexcept {
    QuoteTarget t;
    const double q = static_cast<double>(position) / static_cast<double>(size_);
    t.r = mid_ticks - q * cfg_.gamma * var_per_s * cfg_.tau_s + cfg_.alpha * signal_ticks;
    t.half_spread = 0.5 * total_spread(var_per_s) + cfg_.extra_half_spread_ticks;
    double lo = t.r - t.half_spread, hi = t.r + t.half_spread;
    if (cfg_.beta != 0) {
        const double w = cfg_.beta * std::fabs(signal_ticks);
        if (signal_ticks > 0) hi += w;  // expected up-move: our ask is the adversely selected side
        else if (signal_ticks < 0) lo -= w;
    }
    if (!std::isfinite(lo) || !std::isfinite(hi)) return t;  // both sides off
    t.bid = to_px_floor(lo);
    t.ask = to_px_ceil(hi);
    if (best_ask != kNoAsk && t.bid > best_ask - 1) t.bid = best_ask - 1;  // post-only: never cross
    if (best_bid != kNoBid && t.ask < best_bid + 1) t.ask = best_bid + 1;
    if (t.ask <= t.bid) t.ask = t.bid + 1;
    t.bid_on = position + size_ <= q_max_;
    t.ask_on = -position + size_ <= q_max_;
    return t;
}

SideAction AsStrategy::side_action(bool want, Px target_px, bool has_live, Px live_px, Ts live_ts,
                                   Ts now) const noexcept {
    if (!want) return has_live ? SideAction::Cancel : SideAction::None;
    if (!has_live) return SideAction::Place;
    const double moved = std::fabs(static_cast<double>(target_px) - static_cast<double>(live_px));
    if ((moved > 0 && moved >= cfg_.requote_ticks) || now - live_ts >= cfg_.max_quote_age_us) return SideAction::Replace;
    return SideAction::Keep;
}

}  // namespace mmsim
