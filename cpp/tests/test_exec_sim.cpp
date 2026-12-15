#include <doctest/doctest.h>

#include <memory>
#include <vector>

#include "mmsim/exec_sim.hpp"

using namespace mmsim;

namespace {
Event bk(Side s, Px px, Qty q, Ts exch, Ts local, std::uint8_t flags = kBatchLast) {
    Event e{};
    e.local_ts_us = local;
    e.exch_ts_us = exch;
    e.qty_lots = q;
    e.price_ticks = px;
    e.type = static_cast<std::uint8_t>(EventType::Book);
    e.side = static_cast<std::uint8_t>(s);
    e.flags = flags;
    return e;
}
// Sell aggressor hits bids; buy aggressor lifts asks.
Event tr(Aggressor a, Px px, Qty q, Ts exch, Ts local) {
    Event e{};
    e.local_ts_us = local;
    e.exch_ts_us = exch;
    e.qty_lots = q;
    e.price_ticks = px;
    e.type = static_cast<std::uint8_t>(EventType::Trade);
    e.side = static_cast<std::uint8_t>(a);
    e.flags = kBatchLast;
    return e;
}

ExecConfig cfg(CancelModel m = CancelModel::Uniform, Ts lat = 100) {
    ExecConfig c;
    c.tick_size = 0.1;
    c.lot_size = 0.001;
    c.day = 20241201;
    c.seed = 7;
    c.cancel_model = m;
    c.latency.entry_us = lat;
    c.latency.cancel_us = lat;
    c.engine.window_ticks = 1 << 14;
    c.engine.max_orders = 1 << 14;
    c.engine.far_reserve = 64;
    return c;
}

std::unique_ptr<ExecSim> make(const ExecConfig& c) {
    auto s = std::make_unique<ExecSim>(c);
    s->reset_day(c.day);
    return s;
}

// Book: bid 100 x 10, ask 102 x 10 at exch 1000.
void base_book(ExecSim& s) {
    s.on_event(bk(Side::Bid, 100, 10, 1000, 1050));
    s.on_event(bk(Side::Ask, 102, 10, 1000, 1050));
}

Qty ahead_of(const ExecSim& s, OrderId id, Side side, Px px) {
    Qty a = 0;
    s.engine().for_each_order(side, px, [&](const OrderInfo& o) {
        if (o.id == id) return false;
        if (o.owner == kOwnerExchange) a += o.qty;
        return true;
    });
    return a;
}
Qty behind_of(const ExecSim& s, OrderId id, Side side, Px px) {
    Qty b = 0;
    s.engine().for_each_order_rev(side, px, [&](const OrderInfo& o) {
        if (o.id == id) return false;
        if (o.owner == kOwnerExchange) b += o.qty;
        return true;
    });
    return b;
}
Qty filled(const ExecSim& s, FillSource* src = nullptr) {
    Qty q = 0;
    for (const ExecReport& r : s.reports())
        if (r.type == ReportType::Fill) {
            q += r.qty;
            if (src) *src = r.source;
        }
    return q;
}

// Our bid 5 @100 behind 10 phantom; arrival at exch 2100, activation by a bid-90 row.
OrderId join_bid_100(ExecSim& s, Qty q = 5) {
    base_book(s);
    const SubmitResult r = s.submit(2000, Side::Bid, 100, q);
    REQUIRE(r.id != 0);
    CHECK(r.arrive_exch_ts == 2100);
    s.on_event(bk(Side::Bid, 90, 1, 2100, 2150));  // activates us
    REQUIRE(s.live_orders() == 1);
    CHECK(ahead_of(s, r.id, Side::Bid, 100) == 10);
    return r.id;
}
// ... plus 10 phantom behind us (increase outside our arrival window: all behind).
OrderId join_bid_100_with_behind(ExecSim& s) {
    const OrderId id = join_bid_100(s);
    s.on_event(bk(Side::Bid, 100, 20, 3000, 3050));
    CHECK(ahead_of(s, id, Side::Bid, 100) == 10);
    CHECK(behind_of(s, id, Side::Bid, 100) == 10);
    return id;
}
}  // namespace

TEST_CASE("exec: queue depletion by trades and partial fills") {
    auto s = make(cfg());
    const OrderId id = join_bid_100(*s);
    s->on_event(tr(Aggressor::Sell, 100, 6, 3000, 3100));
    CHECK(filled(*s) == 0);
    CHECK(ahead_of(*s, id, Side::Bid, 100) == 4);
    s->on_event(tr(Aggressor::Sell, 100, 6, 3200, 3300));  // 4 ahead, then 2 of ours
    FillSource src{};
    CHECK(filled(*s, &src) == 2);
    CHECK(src == FillSource::Trade);
    CHECK(s->reports()[0].remaining == 3);
    CHECK(s->portfolio().position() == 2);
    s->on_event(tr(Aggressor::Sell, 100, 10, 3400, 3500));
    CHECK(filled(*s) == 3);
    CHECK(s->live_orders() == 0);
    CHECK(s->portfolio().position() == 5);
    CHECK(s->portfolio().cash_ticks_lots() == -500);
    CHECK(s->stats().ineligible_fills == 0);
    CHECK(s->consistent());
}

TEST_CASE("exec: cancel-position models (10 ahead, us, 10 behind; decrease 5)") {
    SUBCASE("front = optimistic: 5 ahead") {
        auto s = make(cfg(CancelModel::Front));
        const OrderId id = join_bid_100_with_behind(*s);
        s->on_event(bk(Side::Bid, 100, 15, 4000, 4050));
        CHECK(ahead_of(*s, id, Side::Bid, 100) == 5);
        CHECK(behind_of(*s, id, Side::Bid, 100) == 10);
    }
    SUBCASE("back = pessimistic: 10 ahead") {
        auto s = make(cfg(CancelModel::Back));
        const OrderId id = join_bid_100_with_behind(*s);
        s->on_event(bk(Side::Bid, 100, 15, 4000, 4050));
        CHECK(ahead_of(*s, id, Side::Bid, 100) == 10);
        CHECK(behind_of(*s, id, Side::Bid, 100) == 5);
    }
    SUBCASE("uniform: in between, deterministic per seed") {
        Qty a1 = 0, a2 = 0;
        for (Qty* out : {&a1, &a2}) {
            auto s = make(cfg(CancelModel::Uniform));
            const OrderId id = join_bid_100_with_behind(*s);
            s->on_event(bk(Side::Bid, 100, 15, 4000, 4050));
            *out = ahead_of(*s, id, Side::Bid, 100);
            CHECK(*out + behind_of(*s, id, Side::Bid, 100) == 15);
        }
        CHECK(a1 >= 5);
        CHECK(a1 <= 10);
        CHECK(a1 == a2);
    }
    SUBCASE("depletion by cancels then trade fills us") {
        auto s = make(cfg(CancelModel::Front));
        const OrderId id = join_bid_100_with_behind(*s);
        s->on_event(bk(Side::Bid, 100, 10, 4000, 4050));  // front: all 10 ahead cancelled
        CHECK(ahead_of(*s, id, Side::Bid, 100) == 0);
        s->on_event(tr(Aggressor::Sell, 100, 3, 5000, 5100));
        CHECK(filled(*s) == 3);
    }
}

TEST_CASE("exec: L2/phantom reconciliation, no double count (A1-B2)") {
    for (CancelModel m : {CancelModel::Uniform, CancelModel::Front, CancelModel::Back}) {
        CAPTURE(to_string(m));
        // (a) trade first, then the depth update that already contains it
        auto a = make(cfg(m));
        const OrderId ida = join_bid_100_with_behind(*a);
        a->on_event(tr(Aggressor::Sell, 100, 12, 5000, 5100));
        const Qty fa = filled(*a);
        a->on_event(bk(Side::Bid, 100, 8, 5000, 5200));
        // (b) depth decrease first, then the (already reflected) trade
        auto b = make(cfg(m));
        const OrderId idb = join_bid_100_with_behind(*b);
        b->on_event(bk(Side::Bid, 100, 8, 5000, 5100));
        b->on_event(tr(Aggressor::Sell, 100, 12, 5000, 5200));
        const Qty fb = filled(*b);
        CHECK(fa == 2);
        CHECK(fb == fa);
        CHECK(b->stats().reflected_trades == 1);
        CHECK(a->synth().phantom_qty(Side::Bid, 100) == 8);
        CHECK(b->synth().phantom_qty(Side::Bid, 100) == 8);  // trade volume not removed twice
        CHECK(ahead_of(*a, ida, Side::Bid, 100) == 0);
        CHECK(ahead_of(*b, idb, Side::Bid, 100) == 0);
        CHECK(a->consistent());
        CHECK(b->consistent());
    }
}

TEST_CASE("exec: reflected trade without a recorded decrease consumes the front") {
    auto s = make(cfg(CancelModel::Back));
    const OrderId id = join_bid_100_with_behind(*s);
    // depth update at exch 5000 is an increase (adds 4, net of a 3-lot trade)
    s->on_event(bk(Side::Bid, 100, 24, 5000, 5100));
    s->on_event(tr(Aggressor::Sell, 100, 3, 4900, 5200));  // already reflected
    CHECK(filled(*s) == 0);
    CHECK(ahead_of(*s, id, Side::Bid, 100) == 7);
    CHECK(s->synth().phantom_qty(Side::Bid, 100) == 24);
    s->on_event(tr(Aggressor::Sell, 100, 9, 4950, 5300));  // reflected: 7 ahead, 2 of ours
    CHECK(filled(*s) == 2);
    CHECK(s->consistent());
}

TEST_CASE("exec: trade-through fills us before the worse price") {
    auto s = make(cfg());
    const OrderId id = join_bid_100(*s);
    (void)id;
    s->on_event(bk(Side::Bid, 99, 10, 2500, 2550));
    s->on_event(tr(Aggressor::Sell, 99, 20, 3000, 3100));  // sweeps 100 (10 + ours 5), then 99
    CHECK(filled(*s) == 5);
    CHECK(s->live_orders() == 0);
    CHECK(s->synth().phantom_qty(Side::Bid, 99) == 5);
}

TEST_CASE("exec: order-arrival latency (A1-B1)") {
    auto s = make(cfg(CancelModel::Uniform, 5000));
    base_book(*s);
    const SubmitResult r = s->submit(2000, Side::Bid, 101, 5);  // improves the bid, alone
    CHECK(r.arrive_exch_ts == 7000);
    SUBCASE("pending: a trade before arrival cannot fill") {
        s->on_event(tr(Aggressor::Sell, 101, 3, 6000, 6900));
        CHECK(filled(*s) == 0);
    }
    SUBCASE("in the engine, but a later-local trade with exch_ts < arrive never fills") {
        s->on_event(bk(Side::Bid, 90, 1, 7500, 7600));  // activates
        s->on_event(tr(Aggressor::Sell, 101, 3, 6000, 8000));
        CHECK(filled(*s) == 0);
        CHECK(s->stats().pullouts == 1);
        CHECK(s->consistent());
        s->on_event(tr(Aggressor::Sell, 101, 3, 8000, 8100));
        CHECK(filled(*s) == 3);
    }
    SUBCASE("cancel latency: a trade with exch_ts < cancel arrival still fills") {
        s->on_event(bk(Side::Bid, 90, 1, 7500, 7600));
        REQUIRE(s->cancel(9000, r.id));  // arrives 14000
        s->on_event(tr(Aggressor::Sell, 101, 2, 12000, 15000));
        CHECK(filled(*s) == 2);
        s->on_event(tr(Aggressor::Sell, 101, 2, 14500, 15100));  // after the cancel arrived
        CHECK(filled(*s) == 0);
        CHECK(s->live_orders() == 1);  // held for lagging prints
        s->on_event(bk(Side::Bid, 90, 2, 64000, 64100));  // local >= 14000 + 50 ms hold
        CHECK(s->live_orders() == 0);
        REQUIRE(s->reports().size() == 1);
        CHECK(s->reports()[0].type == ReportType::Cancelled);
        CHECK(s->consistent());
    }
}

TEST_CASE("exec: post-only rejects at arrival (A1-S3)") {
    auto s = make(cfg());
    base_book(*s);
    const SubmitResult r = s->submit(2000, Side::Bid, 102, 5);
    REQUIRE(r.id != 0);
    s->on_event(bk(Side::Bid, 90, 1, 2100, 2150));
    REQUIRE(s->reports().size() == 1);
    CHECK(s->reports()[0].type == ReportType::Rejected);
    CHECK(s->reports()[0].reason == RejectReason::PostOnly);
    CHECK(s->stats().rej_post_only == 1);
    CHECK(s->live_orders() == 0);
    CHECK(s->portfolio().position() == 0);
}

TEST_CASE("exec: crossing without a print fills as maker (A1-S2)") {
    auto s = make(cfg());
    base_book(*s);
    const SubmitResult r = s->submit(2000, Side::Bid, 101, 5);
    s->on_event(bk(Side::Bid, 90, 1, 2100, 2150));
    s->on_event(bk(Side::Ask, 101, 3, 3000, 3050));  // ask drops onto our bid, no trade
    FillSource src{};
    CHECK(filled(*s, &src) == 3);
    CHECK(src == FillSource::Cross);
    CHECK(s->reports()[0].px == 101);
    CHECK(s->stats().fill_qty_cross == 3);
    OrderInfo info{};
    REQUIRE(s->engine().get(r.id, info));
    CHECK(info.qty == 2);
    CHECK(s->consistent());
}

TEST_CASE("exec: time-weighted split of an increase (A1-B3)") {
    for (SplitModel m : {SplitModel::TimeWeighted, SplitModel::Pessimistic}) {
        ExecConfig c = cfg();
        c.split_model = m;
        auto s = make(c);
        base_book(*s);
        const SubmitResult r = s->submit(2000, Side::Bid, 100, 5);  // arrives 2100
        s->on_event(bk(Side::Bid, 90, 1, 2000, 2050));               // batch E_prev = 2000
        s->on_event(bk(Side::Bid, 100, 30, 2400, 2500));             // window (2000, 2400]
        // time-weighted: (2100-2000)/(2400-2000) = 1/4 of +20 ahead -> 15 ahead
        CHECK(ahead_of(*s, r.id, Side::Bid, 100) == (m == SplitModel::TimeWeighted ? 15 : 30));
        CHECK(behind_of(*s, r.id, Side::Bid, 100) == (m == SplitModel::TimeWeighted ? 15 : 0));
        s->on_event(bk(Side::Bid, 100, 40, 2800, 2900));  // next window: all behind
        CHECK(ahead_of(*s, r.id, Side::Bid, 100) == (m == SplitModel::TimeWeighted ? 15 : 30));
        s->on_event(tr(Aggressor::Sell, 100, 40, 3000, 3100));
        CHECK(filled(*s) == 5);
        CHECK(s->stats().fill_qty_split == 5);
    }
}

TEST_CASE("exec: reconnect gaps (A1-S4)") {
    std::vector<Event> ev;
    ev.push_back(bk(Side::Bid, 100, 10, 1000, 1050, kSnapshot));
    ev.push_back(bk(Side::Ask, 102, 10, 1000, 1050, kSnapshot | kBatchLast));
    ev.push_back(bk(Side::Bid, 99, 5, 2000, 2050));
    ev.push_back(tr(Aggressor::Sell, 101, 1, 4000, 4050));  // inside the gap
    ev.push_back(bk(Side::Bid, 100, 8, 5000, 5050, kSnapshot));
    ev.push_back(bk(Side::Ask, 102, 9, 5000, 5060, kSnapshot | kBatchLast));
    ev.push_back(bk(Side::Bid, 99, 6, 6000, 6050));
    std::vector<GapRange> gaps;
    find_reconnect_gaps(ev, gaps);
    REQUIRE(gaps.size() == 1);
    CHECK(gaps[0].begin_excl == 2050);
    CHECK(gaps[0].end_incl == 5060);

    ExecConfig c = cfg();
    ExecSim s(c);
    s.reset_day(c.day, gaps);
    CHECK(s.stats().gaps == 1);
    CHECK(s.stats().gap_us == 3010);
    s.on_event(ev[0]);
    s.on_event(ev[1]);
    const SubmitResult r = s.submit(1100, Side::Bid, 101, 5);
    s.on_event(ev[2]);  // activates
    REQUIRE(s.live_orders() == 1);
    s.on_event(ev[3]);  // gap: cancelled, the print cannot fill us
    CHECK(filled(s) == 0);
    REQUIRE(s.reports().size() == 1);
    CHECK(s.reports()[0].id == r.id);
    CHECK(s.reports()[0].reason == RejectReason::Gap);
    CHECK(s.in_gap());
    CHECK(s.submit(4100, Side::Bid, 100, 1).reason == RejectReason::Gap);
    s.on_event(ev[4]);
    s.on_event(ev[5]);
    s.on_event(ev[6]);
    CHECK_FALSE(s.in_gap());
    const SubmitResult r2 = s.submit(6100, Side::Bid, 100, 1);
    CHECK(r2.id != 0);
    s.on_event(bk(Side::Bid, 90, 1, 6300, 6350));
    CHECK(ahead_of(s, r2.id, Side::Bid, 100) == 8);  // rejoined at the back
    CHECK(s.consistent());
}

TEST_CASE("exec: inventory limit") {
    ExecConfig c = cfg();
    c.q_max = 5;
    auto s = make(c);
    base_book(*s);
    CHECK(s->submit(2000, Side::Bid, 100, 3).id != 0);
    CHECK(s->submit(2000, Side::Bid, 99, 3).reason == RejectReason::InventoryLimit);
    CHECK(s->submit(2000, Side::Bid, 99, 2).id != 0);
    CHECK(s->submit(2000, Side::Ask, 102, 5).id != 0);
    CHECK(s->submit(2000, Side::Ask, 103, 1).reason == RejectReason::InventoryLimit);
    CHECK(s->stats().rej_inventory == 2);
}

TEST_CASE("exec: end-of-day liquidation walks the book (A1-S9)") {
    auto s = make(cfg());
    base_book(*s);
    s->on_event(bk(Side::Bid, 99, 10, 1000, 1060));
    s->submit(2000, Side::Bid, 101, 5);
    s->on_event(bk(Side::Bid, 90, 1, 2100, 2150));
    s->on_event(tr(Aggressor::Sell, 101, 5, 3000, 3100));
    REQUIRE(s->portfolio().position() == 5);
    s->on_event(bk(Side::Bid, 100, 3, 3200, 3300));  // bids: 100 x 3, 99 x 10
    s->liquidate(4000);
    CHECK(s->portfolio().position() == 0);
    CHECK(s->stats().liq_qty == 5);
    // bought 5 @101 (maker), sold 3 @100 + 2 @99 (taker)
    CHECK(s->portfolio().cash_ticks_lots() == -505 + 300 + 198);
    // mid = (100 + 102) / 2 = 101: cost = (1*3 + 2*2) ticks*lots * 0.1 * 0.001
    CHECK(s->stats().liq_cost == doctest::Approx(7 * 1e-4));
    const double fees = 505 * 1e-4 * 2e-4 + 498 * 1e-4 * 5e-4;
    CHECK(s->portfolio().fees() == doctest::Approx(fees));
    CHECK(s->stats().liq_fees == doctest::Approx(498 * 1e-4 * 5e-4));
}

TEST_CASE("exec: reflected print matched to the earliest covering decrease, not the last depth update (A1-B2)") {
    // 10 ahead, us 5, 10 behind. Decrease at E1 = 5000 reflects a 4-lot print at 4900;
    // a second update at the same level (E2 = 5050, +2) arrives before the print. The
    // print must use the E1 record: front consumption leaves 6 ahead in every model
    // (v0 matched only r.exch == last depth, missed it and rotated the full print on
    // top of the cancel share: 2 ahead under Front).
    for (CancelModel m : {CancelModel::Uniform, CancelModel::Front, CancelModel::Back}) {
        CAPTURE(to_string(m));
        auto s = make(cfg(m));
        const OrderId id = join_bid_100_with_behind(*s);
        s->on_event(bk(Side::Bid, 100, 16, 5000, 5100));
        s->on_event(bk(Side::Bid, 100, 18, 5050, 5150));
        s->on_event(tr(Aggressor::Sell, 100, 4, 4900, 5200));
        CHECK(filled(*s) == 0);
        CHECK(s->stats().reflected_trades == 1);
        CHECK(s->stats().recon_records_used == 1);
        CHECK(ahead_of(*s, id, Side::Bid, 100) == 6);
        CHECK(s->synth().phantom_qty(Side::Bid, 100) == 18);
        CHECK(s->consistent());
    }
}

TEST_CASE("exec: trade-through via the reflected path fills the better-priced order first") {
    auto s = make(cfg());
    const OrderId id = join_bid_100(*s);
    s->on_event(bk(Side::Bid, 99, 10, 2500, 2550));
    s->on_event(bk(Side::Bid, 99, 5, 3000, 3050));  // depth already reflects the print
    s->on_event(tr(Aggressor::Sell, 99, 20, 2900, 3100));
    FillSource src{};
    CHECK(filled(*s, &src) == 5);
    CHECK(src == FillSource::Reflected);
    CHECK(s->stats().reflected_trades == 1);
    CHECK(s->live_orders() == 0);
    OrderInfo info{};
    CHECK_FALSE(s->engine().get(id, info));
    CHECK(s->synth().phantom_qty(Side::Bid, 99) == 5);  // not consumed twice
    CHECK(s->consistent());
}

TEST_CASE("exec: lagging print after the cancel hold expired is dropped and counted") {
    auto s = make(cfg(CancelModel::Uniform, 5000));
    base_book(*s);
    const SubmitResult r = s->submit(2000, Side::Bid, 101, 5);  // arrives 7000
    s->on_event(bk(Side::Bid, 90, 1, 7500, 7600));            // activates
    REQUIRE(s->cancel(9000, r.id));                             // arrives 14000, held to local 64000
    s->on_event(tr(Aggressor::Sell, 101, 2, 13000, 65000));     // eligible exch ts, order already removed
    CHECK(filled(*s) == 0);
    CHECK(s->live_orders() == 0);
    CHECK(s->stats().dropped_prints == 1);
    CHECK(s->stats().dropped_print_qty == 2);
    s->on_event(tr(Aggressor::Sell, 101, 2, 14000, 65100));  // after the cancel arrived: not dropped
    s->on_event(tr(Aggressor::Sell, 102, 2, 13000, 65200));  // does not reach 101
    CHECK(s->stats().dropped_prints == 1);
}

TEST_CASE("exec: each of our orders at a level gets its own split placement (A1-B3)") {
    auto s = make(cfg());
    base_book(*s);
    const SubmitResult a = s->submit(2000, Side::Bid, 100, 1);  // arrives 2100
    const SubmitResult b = s->submit(2200, Side::Bid, 100, 1);  // arrives 2300
    s->on_event(bk(Side::Bid, 90, 1, 2000, 2050));               // E_prev = 2000
    s->on_event(bk(Side::Bid, 100, 30, 2400, 2500));             // +20 in window (2000, 2400]
    // a: 1/4 of 20 = 5 ahead; b: 3/4 = 15 ahead (5 of them already ahead of a)
    CHECK(ahead_of(*s, a.id, Side::Bid, 100) == 15);
    CHECK(ahead_of(*s, b.id, Side::Bid, 100) == 25);
    CHECK(behind_of(*s, b.id, Side::Bid, 100) == 5);
    CHECK(s->stats().splits == 2);
    CHECK(s->stats().split_ahead_qty == 20);
    CHECK(s->consistent());
}

TEST_CASE("exec: a day's latency draws and ids do not depend on earlier days") {
    ExecConfig c = cfg();
    c.latency.jitter_us = 1000;
    auto run_day = [](ExecSim& s, std::uint32_t day) {
        s.reset_day(day);
        base_book(s);
        std::vector<std::pair<OrderId, Ts>> out;
        for (Ts t = 2000; t < 2010; ++t) {
            const SubmitResult r = s.submit(t, Side::Bid, 99, 1);
            out.emplace_back(r.id, r.arrive_exch_ts);
            s.cancel(t, r.id);
        }
        return out;
    };
    auto x = make(c);
    const auto a = run_day(*x, 20241201);
    const auto b_after_a = run_day(*x, 20241202);
    auto y = make(c);
    const auto b_fresh = run_day(*y, 20241202);
    CHECK(b_after_a == b_fresh);
    CHECK(a != b_fresh);  // the day is part of the jitter key
}

TEST_CASE("exec: liquidation applies the cancel latency and penalises the shortfall (A1-S9)") {
    SUBCASE("orders stay fillable until their cancels arrive; no new submits") {
        auto s = make(cfg());
        join_bid_100(*s);
        s->begin_liquidation(2500);  // cancel arrives 2600
        CHECK(s->submit(2500, Side::Ask, 102, 1).reason == RejectReason::Liquidating);
        s->on_event(tr(Aggressor::Sell, 100, 12, 2550, 2560));
        CHECK(filled(*s) == 2);
        s->liquidate(3000);
        CHECK(s->live_orders() == 0);
        CHECK(s->portfolio().position() == 0);
        CHECK(s->stats().liq_qty == 2);  // 1 @90, 1 shortfall
    }
    SUBCASE("shortfall beyond the walked levels is priced worse than the last level") {
        auto s = make(cfg());
        base_book(*s);
        s->submit(2000, Side::Bid, 101, 5);
        s->on_event(bk(Side::Bid, 90, 1, 2100, 2150));
        s->on_event(tr(Aggressor::Sell, 101, 5, 3000, 3100));
        REQUIRE(s->portfolio().position() == 5);
        s->on_event(bk(Side::Bid, 90, 0, 3150, 3200));
        s->on_event(bk(Side::Bid, 100, 3, 3200, 3300));  // bids: 100 x 3 only
        s->liquidate(4000);
        CHECK(s->portfolio().position() == 0);
        CHECK(s->stats().liq_shortfall_qty == 2);
        // 3 @100, shortfall 2 @ floor(100 * (1 - 50 bps)) = 99
        CHECK(s->portfolio().cash_ticks_lots() == -505 + 300 + 198);
        CHECK(s->stats().liq_penalty == doctest::Approx(2 * 1e-4));
    }
}
