#include <doctest/doctest.h>

#include "mmsim/portfolio.hpp"

using namespace mmsim;

TEST_CASE("portfolio: exact cash, position, fees and marks") {
    Portfolio p(0.1, 0.001);
    FeeModel f;  // 2 / 5 bps
    const double f1 = p.on_fill(Side::Bid, 1000, 2, true, f);   // buy 2 @1000
    const double f2 = p.on_fill(Side::Ask, 1003, 2, true, f);   // sell 2 @1003
    const double f3 = p.on_fill(Side::Ask, 1001, 1, false, f);  // sell 1 @1001 (taker)
    CHECK(f1 == doctest::Approx(1000 * 2 * 1e-4 * 2e-4));
    CHECK(f3 == doctest::Approx(1001 * 1 * 1e-4 * 5e-4));
    CHECK(p.position() == -1);
    CHECK(p.cash_ticks_lots() == -2000 + 2006 + 1001);
    CHECK(p.fees() == doctest::Approx(f1 + f2 + f3));
    CHECK(p.maker_fills() == 2);
    CHECK(p.taker_fills() == 1);
    CHECK(p.max_abs_position() == 2);
    // equity at mid 1002: (1007 - 1002) ticks*lots * 1e-4 - fees
    CHECK(p.equity_mid(1001, 1003) == doctest::Approx(5 * 1e-4 - p.fees()));
    // short: liquidation mark is the ask
    CHECK(p.equity_liq(1001, 1003) == doctest::Approx(4 * 1e-4 - p.fees()));
    p.sample(60'000'000, 1001, 1003);
    REQUIRE(p.series().size() == 1);
    CHECK(p.series()[0].position == -1);
    p.reset();
    CHECK(p.position() == 0);
    CHECK(p.cash_ticks_lots() == 0);
    CHECK(p.series().empty());
}
