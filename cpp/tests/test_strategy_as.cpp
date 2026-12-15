#include <doctest/doctest.h>

#include <cmath>

#include "mmsim/strategy_as.hpp"

using namespace mmsim;

namespace {
AsConfig base_cfg() {
    AsConfig c;
    c.gamma = 0.01;
    c.tau_s = 10.0;
    c.k_default = 0.5;
    c.q_max_units = 5;
    return c;
}
}  // namespace

TEST_CASE("strategy_as: reservation price and spread follow the closed form") {
    AsConfig c = base_cfg();
    AsStrategy s(c);
    s.set_order_size(10);  // q_unit = 10 lots
    const double var = 4.0;  // ticks^2 / s
    const double mid = 100000.5;
    // q = 20 / 10 = 2: r = s - 2 * 0.01 * 4 * 10 = s - 0.8
    QuoteTarget t = s.target(mid, 100000, 100001, var, 20, 0.0);
    CHECK(t.r == doctest::Approx(mid - 0.8));
    const double delta = 0.01 * 4 * 10 + (2 / 0.01) * std::log(1 + 0.01 / 0.5);
    CHECK(s.total_spread(var) == doctest::Approx(delta));
    CHECK(t.half_spread == doctest::Approx(delta / 2));
    CHECK(t.bid == static_cast<Px>(std::floor(t.r - delta / 2)));
    CHECK(t.ask == static_cast<Px>(std::ceil(t.r + delta / 2)));
    CHECK(t.bid < t.ask);
}

TEST_CASE("strategy_as: gamma -> 0 is the risk-neutral limit (no skew, delta -> 2/k)") {
    AsConfig c = base_cfg();
    c.gamma = 1e-9;
    AsStrategy s(c);
    s.set_order_size(1);
    CHECK(s.total_spread(100.0) == doctest::Approx(2.0 / 0.5).epsilon(1e-6));
    const QuoteTarget t = s.target(5000.5, 5000, 5001, 100.0, 4, 0.0);
    CHECK(t.r == doctest::Approx(5000.5).epsilon(1e-8));
    // a larger gamma widens by the risk term and skews against inventory
    c.gamma = 0.05;
    AsStrategy s2(c);
    s2.set_order_size(1);
    CHECK(s2.total_spread(100.0) > s.total_spread(100.0));
    const QuoteTarget t2 = s2.target(5000.5, 5000, 5001, 100.0, 4, 0.0);
    CHECK(t2.r < t.r);  // long -> lower reservation price
}

TEST_CASE("strategy_as: skew grows with gamma and inventory sign") {
    AsConfig c = base_cfg();
    c.k_default = 2.0;
    double prev_skew = 0;
    for (double g : {0.001, 0.01, 0.1}) {
        c.gamma = g;
        AsStrategy s(c);
        s.set_order_size(1);
        const QuoteTarget lng = s.target(1000.5, 1000, 1001, 9.0, 3, 0.0);
        const QuoteTarget sht = s.target(1000.5, 1000, 1001, 9.0, -3, 0.0);
        const double skew = sht.r - lng.r;
        CHECK(skew > prev_skew);
        prev_skew = skew;
    }
}

TEST_CASE("strategy_as: quotes never cross the touch, bid < ask") {
    AsConfig c = base_cfg();
    c.gamma = 0.5;
    AsStrategy s(c);
    s.set_order_size(1);
    // big long inventory pushes r far below the bid: ask clamps at best_bid + 1
    QuoteTarget t = s.target(1000.5, 1000, 1001, 50.0, 4, 0.0);
    CHECK(t.ask >= 1001);
    CHECK(t.bid < t.ask);
    // big short inventory: bid clamps at best_ask - 1
    t = s.target(1000.5, 1000, 1001, 50.0, -4, 0.0);
    CHECK(t.bid <= 1000);
    CHECK(t.bid < t.ask);
    // (almost) zero spread: still strictly apart
    AsConfig z = base_cfg();
    z.gamma = 1e-9;
    z.k_default = 1e9;
    AsStrategy sz(z);
    t = sz.target(1000.0, 999, 1001, 0.0, 0, 0.0);
    CHECK(t.bid < t.ask);
    CHECK(t.ask - t.bid <= 2);
}

TEST_CASE("strategy_as: inventory hard limit withdraws the side that adds exposure") {
    AsConfig c = base_cfg();
    c.q_max_units = 3;
    AsStrategy s(c);
    s.set_order_size(2);  // q_max = 6 lots
    CHECK(s.q_max_lots() == 6);
    QuoteTarget t = s.target(100.5, 100, 101, 1.0, 4, 0.0);
    CHECK(t.bid_on);  // 4 + 2 <= 6
    CHECK(t.ask_on);
    t = s.target(100.5, 100, 101, 1.0, 5, 0.0);
    CHECK_FALSE(t.bid_on);
    CHECK(t.ask_on);
    t = s.target(100.5, 100, 101, 1.0, -6, 0.0);
    CHECK(t.bid_on);
    CHECK_FALSE(t.ask_on);
}

TEST_CASE("strategy_as: ML hook shifts r by alpha * signal; beta widens the adverse side") {
    AsConfig c = base_cfg();
    c.alpha = 0.5;
    AsStrategy s(c);
    s.set_order_size(1);
    const QuoteTarget t0 = s.target(1000.5, 1000, 1001, 1.0, 0, 0.0);
    const QuoteTarget t1 = s.target(1000.5, 1000, 1001, 1.0, 0, 4.0);
    CHECK(t1.r - t0.r == doctest::Approx(2.0));
    c.alpha = 0;
    c.beta = 1.0;
    AsStrategy sb(c);
    sb.set_order_size(1);
    const QuoteTarget b0 = sb.target(1000.5, 990, 1011, 1.0, 0, 0.0);
    const QuoteTarget up = sb.target(1000.5, 990, 1011, 1.0, 0, 3.0);
    const QuoteTarget dn = sb.target(1000.5, 990, 1011, 1.0, 0, -3.0);
    CHECK(up.ask == b0.ask + 3);
    CHECK(up.bid == b0.bid);
    CHECK(dn.bid == b0.bid - 3);
    CHECK(dn.ask == b0.ask);
}

TEST_CASE("strategy_as: requote threshold and max quote age") {
    AsConfig c = base_cfg();
    c.requote_ticks = 2;
    c.max_quote_age_us = 1'000'000;
    AsStrategy s(c);
    CHECK(s.side_action(true, 100, false, 0, 0, 10) == SideAction::Place);
    CHECK(s.side_action(true, 101, true, 100, 0, 10) == SideAction::Keep);
    CHECK(s.side_action(true, 102, true, 100, 0, 10) == SideAction::Replace);
    CHECK(s.side_action(true, 98, true, 100, 0, 10) == SideAction::Replace);
    CHECK(s.side_action(true, 100, true, 100, 0, 1'000'000) == SideAction::Replace);
    CHECK(s.side_action(false, 100, true, 100, 0, 10) == SideAction::Cancel);
    CHECK(s.side_action(false, 100, false, 0, 0, 10) == SideAction::None);
}

TEST_CASE("strategy_as: A1-N4 order size = notional, capped at 5% of median touch") {
    // BTC-like: mid 1,000,000 ticks * 0.1 = 100,000 USDT; lot 0.001 -> 100 USDT per lot
    CHECK(as_order_size(1000.0, 1'000'000, 0.1, 0.001, 0.0, 0.05) == 10);   // no cap info
    CHECK(as_order_size(1000.0, 1'000'000, 0.1, 0.001, 1000.0, 0.05) == 10);  // cap 50
    CHECK(as_order_size(1000.0, 1'000'000, 0.1, 0.001, 100.0, 0.05) == 5);   // cap 5
    CHECK(as_order_size(1000.0, 1'000'000, 0.1, 0.001, 10.0, 0.05) == 1);    // never below 1 lot
    TouchMedian tm(8);
    for (Qty q : {5, 1, 9, 3, 7}) tm.add(q);
    CHECK(tm.median() == 5.0);
    tm.add(11);
    CHECK(tm.median() == 6.0);
    for (int i = 0; i < 10; ++i) tm.add(100);  // beyond capacity: dropped
    CHECK(tm.size() == 8);
}

TEST_CASE("strategy_as: sigma EWMA recovers a known variance rate and breaks on gaps") {
    SigmaEwma sg(30.0);
    // mid alternates +-1 tick every 100 ms: r^2/dt = 1 / 0.1 = 10 ticks^2/s
    double mid = 1000.0;
    for (int i = 0; i < 5000; ++i) {
        sg.on_sample(static_cast<Ts>(i) * 100'000, mid, true);
        mid += (i % 2) ? -1.0 : 1.0;
    }
    CHECK(sg.var_per_s() == doctest::Approx(10.0));
    const auto n = sg.n_returns();
    sg.on_sample(500'100'000, 0, false);           // gap / invalid
    sg.on_sample(500'200'000, 5000.0, true);       // big jump across the gap is not a return
    CHECK(sg.n_returns() == n);
    CHECK(sg.var_per_s() == doctest::Approx(10.0));
    // debiased: one return already gives its own value
    SigmaEwma one(60.0);
    one.on_sample(0, 10.0, true);
    one.on_sample(1'000'000, 12.0, true);
    CHECK(one.var_per_s() == doctest::Approx(4.0));
}

TEST_CASE("strategy_as: k calibration recovers an exponential depth profile") {
    KCalibrator kc;
    // prints at d = 0.5 + j ticks with counts N_j = round(10000 * exp(-k * j)), k = 0.7
    const double k = 0.7;
    for (int j = 0; j < 20; ++j) {
        const int n = static_cast<int>(std::lround(10000 * std::exp(-k * j)));
        for (int i = 0; i < n; ++i) kc.add(1000 + j, 999.5);  // above mid
    }
    const KFit f = kc.fit(1800.0, 20);
    CHECK(f.ok);
    CHECK(f.k == doctest::Approx(k).epsilon(0.05));
    CHECK(f.points >= 5);
    const KFit near = kc.fit(1800.0, 20, 3.0);  // only d <= 3 ticks
    CHECK(near.ok);
    CHECK(near.points == 3);
    CHECK(near.k == doctest::Approx(k).epsilon(0.05));
    // too few prints -> not ok (caller falls back to k_default)
    KCalibrator few;
    few.add(1000, 999.5);
    CHECK_FALSE(few.fit(1800.0, 20).ok);
}

TEST_CASE("fill gate: threshold, hysteresis, reducing side, no prediction") {
    FillGateConfig c;
    c.on = true;
    c.min_net_bp = -2.0;
    c.hysteresis_bp = 1.0;
    c.reduce_frac = 0.5;
    FillGate g(c);
    CHECK(g.allow(0, -2.0, 0, 10));        // at the threshold: quoted
    CHECK_FALSE(g.allow(0, -2.1, 0, 10));  // below: withdrawn
    CHECK_FALSE(g.allow(0, -1.5, 0, 10));  // inside the band: stays withdrawn
    CHECK(g.allow(1, -1.5, 0, 10));        // the ask has its own state
    CHECK(g.allow(0, -1.0, 0, 10));        // at the upper edge: back
    CHECK(g.allow(0, -1.5, 0, 10));        // inside the band: stays
    CHECK(g.stats.flips == 2);
    CHECK(g.stats.withheld[0] == 2);
    CHECK(g.stats.withheld[1] == 0);

    // Long 6 of 10: the ask reduces and is kept, the bid is not. At exactly half, neither.
    CHECK(g.allow(1, -9.0, 6, 10));
    CHECK_FALSE(g.allow(0, -9.0, 6, 10));
    CHECK(g.stats.overrides == 1);
    CHECK_FALSE(g.allow(1, -9.0, 5, 10));
    CHECK(g.allow(0, -9.0, -6, 10));
    // The override does not reopen the side's state, a missing prediction does.
    CHECK_FALSE(g.allow(0, -1.5, 0, 10));
    g.no_prediction();
    CHECK(g.allow(0, -1.5, 0, 10));
}
