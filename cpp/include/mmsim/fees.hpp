#pragma once
// Maker / taker fees in basis points of notional, per fill (SPEC §5 "Fees").
// Default: Binance USDT-M base tier, maker +2.0 bps, taker +5.0 bps. A negative rate is
// a rebate (fee < 0 = cash received). Fees are the only doubles in the fill path; prices
// and quantities stay integer ticks and lots.
#include "mmsim/types.hpp"

namespace mmsim {

struct FeeModel {
    double maker_bps = 2.0;
    double taker_bps = 5.0;

    // Fee in quote currency for a fill of qty lots at px ticks (positive = paid).
    [[nodiscard]] double fee(Px px, Qty qty, bool maker, double tick_size, double lot_size) const noexcept {
        const double notional = static_cast<double>(px) * tick_size * static_cast<double>(qty) * lot_size;
        return notional * (maker ? maker_bps : taker_bps) * 1e-4;
    }
};

}  // namespace mmsim
