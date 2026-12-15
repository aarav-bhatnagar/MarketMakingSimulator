#pragma once
// Inventory, cash, fees and equity (SPEC §4 "portfolio", §5).
//
// Exact integer accounting: position in lots, cash in ticks*lots (signed int64; a BTC day
// of ~1e12 ticks*lots per fill leaves >1e6 x headroom). Fees are doubles in quote
// currency. Equity (quote) = cash + position * mark - fees. Marks: mid, or the
// liquidation side (bid for a long, ask for a short; SPEC §5 A1-S9).
// The sampled PnL series is preallocated (reserve) so sampling never allocates while
// it stays within the reserved capacity.
#include <cstdint>
#include <vector>

#include "mmsim/fees.hpp"
#include "mmsim/types.hpp"

namespace mmsim {

struct PnlSample {
    Ts ts;
    double equity;      // quote currency, marked to mid
    double equity_liq;  // marked at the liquidation side
    Qty position;
    double fees;
};

class Portfolio {
public:
    Portfolio(double tick_size = 1.0, double lot_size = 1.0, std::size_t series_reserve = 2048)
        : tick_(tick_size), lot_(lot_size) {
        series_.reserve(series_reserve);
    }

    // Our order on side `side` (Bid = we buy) filled qty lots at px. Returns the fee.
    double on_fill(Side side, Px px, Qty qty, bool maker, const FeeModel& fm) noexcept {
        const std::int64_t tl = static_cast<std::int64_t>(px) * qty;
        if (side == Side::Bid) {
            pos_ += qty;
            cash_tl_ -= tl;
            bought_ += qty;
        } else {
            pos_ -= qty;
            cash_tl_ += tl;
            sold_ += qty;
        }
        const double f = fm.fee(px, qty, maker, tick_, lot_);
        fees_ += f;
        (maker ? maker_fills_ : taker_fills_) += 1;
        (maker ? maker_qty_ : taker_qty_) += qty;
        notional_tl_ += tl;
        const Qty a = pos_ < 0 ? -pos_ : pos_;
        if (a > max_abs_pos_) max_abs_pos_ = a;
        return f;
    }

    [[nodiscard]] Qty position() const noexcept { return pos_; }
    [[nodiscard]] std::int64_t cash_ticks_lots() const noexcept { return cash_tl_; }
    [[nodiscard]] double cash() const noexcept { return static_cast<double>(cash_tl_) * tick_ * lot_; }
    [[nodiscard]] double fees() const noexcept { return fees_; }
    // Equity marked at a price in ticks (may be fractional, e.g. the mid).
    [[nodiscard]] double equity(double mark_ticks) const noexcept {
        return (static_cast<double>(cash_tl_) + static_cast<double>(pos_) * mark_ticks) * tick_ * lot_ - fees_;
    }
    [[nodiscard]] double equity_mid(Px bid, Px ask) const noexcept {
        return equity(0.5 * (static_cast<double>(bid) + static_cast<double>(ask)));
    }
    // Marked at the side we would liquidate into.
    [[nodiscard]] double equity_liq(Px bid, Px ask) const noexcept {
        return equity(static_cast<double>(pos_ >= 0 ? bid : ask));
    }

    void sample(Ts ts, Px bid, Px ask) {
        series_.push_back(PnlSample{ts, equity_mid(bid, ask), equity_liq(bid, ask), pos_, fees_});
    }
    // Removes the newest sample, so that the next one closes a longer interval.
    void drop_last_sample() noexcept {
        if (!series_.empty()) series_.pop_back();
    }
    [[nodiscard]] const std::vector<PnlSample>& series() const noexcept { return series_; }

    [[nodiscard]] Qty bought() const noexcept { return bought_; }
    [[nodiscard]] Qty sold() const noexcept { return sold_; }
    [[nodiscard]] Qty max_abs_position() const noexcept { return max_abs_pos_; }
    [[nodiscard]] std::uint64_t maker_fills() const noexcept { return maker_fills_; }
    [[nodiscard]] std::uint64_t taker_fills() const noexcept { return taker_fills_; }
    [[nodiscard]] Qty maker_qty() const noexcept { return maker_qty_; }
    [[nodiscard]] Qty taker_qty() const noexcept { return taker_qty_; }
    [[nodiscard]] std::int64_t traded_notional_ticks_lots() const noexcept { return notional_tl_; }
    [[nodiscard]] double tick_size() const noexcept { return tick_; }
    [[nodiscard]] double lot_size() const noexcept { return lot_; }

    void reset() noexcept {
        pos_ = bought_ = sold_ = max_abs_pos_ = maker_qty_ = taker_qty_ = 0;
        cash_tl_ = notional_tl_ = 0;
        fees_ = 0;
        maker_fills_ = taker_fills_ = 0;
        series_.clear();
    }

private:
    double tick_, lot_;
    Qty pos_ = 0, bought_ = 0, sold_ = 0, max_abs_pos_ = 0, maker_qty_ = 0, taker_qty_ = 0;
    std::int64_t cash_tl_ = 0, notional_tl_ = 0;
    double fees_ = 0;
    std::uint64_t maker_fills_ = 0, taker_fills_ = 0;
    std::vector<PnlSample> series_;
};

}  // namespace mmsim
