#include <doctest/doctest.h>

#include "mmsim/fees.hpp"

using namespace mmsim;

TEST_CASE("fees: maker/taker bps arithmetic and rebates") {
    FeeModel f;  // 2.0 / 5.0 bps
    // 1,000,000 ticks * 0.1 = 100,000 USDT; 10 lots * 0.001 = 0.01 BTC -> notional 1000
    CHECK(f.fee(1'000'000, 10, true, 0.1, 0.001) == doctest::Approx(0.2));
    CHECK(f.fee(1'000'000, 10, false, 0.1, 0.001) == doctest::Approx(0.5));
    FeeModel zero{0.0, 5.0};
    CHECK(zero.fee(1'000'000, 10, true, 0.1, 0.001) == 0.0);
    FeeModel rebate{-0.5, 5.0};
    CHECK(rebate.fee(1'000'000, 10, true, 0.1, 0.001) == doctest::Approx(-0.05));
    CHECK(f.fee(1'000'000, 0, true, 0.1, 0.001) == 0.0);
}
