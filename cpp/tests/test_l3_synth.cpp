#include <doctest/doctest.h>

#include <memory>
#include <vector>

#include "mmsim/l3_synth.hpp"
#include "mmsim/matching_engine.hpp"
#include "mmsim/synth.hpp"

using namespace mmsim;

namespace {
Event bk(Side s, Px px, Qty q, std::uint8_t flags = kBatchLast, Ts exch = 0) {
    Event e{};
    e.local_ts_us = exch + 1000;
    e.exch_ts_us = exch;
    e.qty_lots = q;
    e.price_ticks = px;
    e.type = static_cast<std::uint8_t>(EventType::Book);
    e.side = static_cast<std::uint8_t>(s);
    e.flags = flags;
    return e;
}
Event tr(Aggressor a, Px px, Qty q, Ts exch = 0) {
    Event e{};
    e.local_ts_us = exch + 1000;
    e.exch_ts_us = exch;
    e.qty_lots = q;
    e.price_ticks = px;
    e.type = static_cast<std::uint8_t>(EventType::Trade);
    e.side = static_cast<std::uint8_t>(a);
    e.flags = kBatchLast;
    return e;
}

MatchingEngine::Config ecfg() {
    MatchingEngine::Config c;
    c.window_ticks = 1 << 14;
    c.max_orders = 1 << 16;
    c.far_reserve = 64;
    return c;
}
L3SynthConfig scfg(CancelModel m, std::uint64_t seed = 1) {
    L3SynthConfig c;
    c.cancel_model = m;
    c.seed = seed;
    c.level_reserve = 64;
    return c;
}

std::vector<Qty> queue(const MatchingEngine& e, Side s, Px px) {
    std::vector<Qty> q;
    e.for_each_order(s, px, [&](const OrderInfo& o) {
        q.push_back(o.owner ? -o.qty : o.qty);  // own orders shown negative
        return true;
    });
    return q;
}
using Q = std::vector<Qty>;
}  // namespace

TEST_CASE("l3_synth: increases add phantom orders at the back of the queue") {
    MatchingEngine eng(ecfg());
    L3Synth<MatchingEngine> s(eng, scfg(CancelModel::Uniform));
    s.on_event(bk(Side::Bid, 100, 10));
    s.on_event(bk(Side::Bid, 100, 15));
    CHECK(queue(eng, Side::Bid, 100) == Q{10, 5});
    // our order joins the queue; the next increase lands behind us
    REQUIRE(eng.add_limit(1, Side::Bid, 100, 7, NoFill{}, kOwnerSelf).status == Status::Ok);
    s.on_event(bk(Side::Bid, 100, 18));
    CHECK(queue(eng, Side::Bid, 100) == Q{10, 5, -7, 3});
    CHECK(s.phantom_qty(Side::Bid, 100) == 18);
    CHECK(s.l2_qty(Side::Bid, 100) == 18);
    CHECK(s.stats().phantom_adds == 3);
    CHECK(s.drift_qty() == 0);
}

TEST_CASE("l3_synth: cancel-position models front / back") {
    SUBCASE("front") {
        MatchingEngine eng(ecfg());
        L3Synth<MatchingEngine> s(eng, scfg(CancelModel::Front));
        for (Qty x : {10, 15, 23}) s.on_event(bk(Side::Ask, 200, x));
        CHECK(queue(eng, Side::Ask, 200) == Q{10, 5, 8});
        s.on_event(bk(Side::Ask, 200, 18));  // -5 from the oldest: partial, keeps priority
        CHECK(queue(eng, Side::Ask, 200) == Q{5, 5, 8});
        s.on_event(bk(Side::Ask, 200, 4));  // -14: 5, 5 full, 8 -> 4
        CHECK(queue(eng, Side::Ask, 200) == Q{4});
        CHECK(s.stats().cancels_full == 2);
        CHECK(s.stats().cancels_partial == 2);
    }
    SUBCASE("back") {
        MatchingEngine eng(ecfg());
        L3Synth<MatchingEngine> s(eng, scfg(CancelModel::Back));
        for (Qty x : {10, 15, 23}) s.on_event(bk(Side::Ask, 200, x));
        s.on_event(bk(Side::Ask, 200, 18));
        CHECK(queue(eng, Side::Ask, 200) == Q{10, 5, 3});
        s.on_event(bk(Side::Ask, 200, 9));
        CHECK(queue(eng, Side::Ask, 200) == Q{9});
    }
    SUBCASE("own orders are never cancelled by the model") {
        for (CancelModel m : {CancelModel::Front, CancelModel::Back, CancelModel::Uniform}) {
            MatchingEngine eng(ecfg());
            L3Synth<MatchingEngine> s(eng, scfg(m));
            s.on_event(bk(Side::Bid, 100, 10));
            eng.add_limit(1, Side::Bid, 100, 7, NoFill{}, kOwnerSelf);
            s.on_event(bk(Side::Bid, 100, 16));
            s.on_event(bk(Side::Bid, 100, 3));
            CHECK(s.phantom_qty(Side::Bid, 100) == 3);
            CHECK(eng.level_own_qty(Side::Bid, 100) == 7);
            s.on_event(bk(Side::Bid, 100, 0));  // level delete removes all phantoms only
            CHECK(queue(eng, Side::Bid, 100) == Q{-7});
            CHECK(s.stats().engine_errors == 0);
        }
    }
}

TEST_CASE("l3_synth: uniform model is volume-weighted (pro-rata in expectation)") {
    // Queue: phantom 60, our 10, phantom 20, phantom 20. Cancel 10 of the 100 phantom lots.
    // Pro-rata expectation: 6 from the first order (ahead of us), 4 from behind.
    double ahead = 0;
    const int kRuns = 400;
    for (int seed = 1; seed <= kRuns; ++seed) {
        MatchingEngine eng(ecfg());
        L3Synth<MatchingEngine> s(eng, scfg(CancelModel::Uniform, static_cast<std::uint64_t>(seed)));
        s.on_event(bk(Side::Bid, 100, 60));
        eng.add_limit(1, Side::Bid, 100, 10, NoFill{}, kOwnerSelf);
        s.on_event(bk(Side::Bid, 100, 80));
        s.on_event(bk(Side::Bid, 100, 100));
        s.on_event(bk(Side::Bid, 100, 90));
        const Q q = queue(eng, Side::Bid, 100);
        REQUIRE(q.size() >= 3);
        ahead += static_cast<double>(60 - q[0]);
        CHECK(s.phantom_qty(Side::Bid, 100) == 90);
        CHECK(eng.level_own_qty(Side::Bid, 100) == 10);
    }
    const double mean_ahead = ahead / kRuns;
    MESSAGE("uniform: mean cancelled ahead of us " << mean_ahead << " (pro-rata 6.0)");
    CHECK(mean_ahead == doctest::Approx(6.0).epsilon(0.1));
}

TEST_CASE("l3_synth: trade reconciliation does not double count") {
    MatchingEngine eng(ecfg());
    L3Synth<MatchingEngine> s(eng, scfg(CancelModel::Uniform));
    s.on_event(bk(Side::Ask, 100, 10, kBatchLast, 1000));
    s.on_event(bk(Side::Bid, 99, 10, kBatchLast, 1000));
    eng.add_limit(1, Side::Ask, 100, 3, NoFill{}, kOwnerSelf);  // behind 10 phantom lots
    std::vector<Fill> fills;
    s.on_event(tr(Aggressor::Buy, 100, 4, 2000), [&](const Fill& f) { fills.push_back(f); });
    REQUIRE(fills.size() == 1);
    CHECK(fills[0].maker_owner == kOwnerExchange);
    CHECK(s.phantom_qty(Side::Ask, 100) == 6);
    // between the trade and the L2 update, drift is explained by the trade
    CHECK(s.drift_qty() == 4);
    CHECK(s.unexplained_drift_qty() == 0);
    const auto adds = s.stats().phantom_adds;
    s.on_event(bk(Side::Ask, 100, 6, kBatchLast, 2001));  // L2 now reports the trade
    CHECK(s.stats().recon_exact == 1);
    CHECK(s.stats().phantom_adds == adds);  // no re-add
    CHECK(s.stats().cancels_full + s.stats().cancels_partial == 0);
    CHECK(s.drift_qty() == 0);
    CHECK(queue(eng, Side::Ask, 100) == Q{6, -3});
    // we fill only after the volume ahead of us has traded
    fills.clear();
    s.on_event(tr(Aggressor::Buy, 100, 8, 3000), [&](const Fill& f) { fills.push_back(f); });
    REQUIRE(fills.size() == 2);
    CHECK(fills[0].qty == 6);
    CHECK(fills[1].maker_id == 1);
    CHECK(fills[1].qty == 2);
    CHECK(s.stats().trade_own_qty == 2);
    CHECK(s.stats().trade_unfilled_qty == 0);
    CHECK(s.unexplained_drift_qty() == 0);
}

TEST_CASE("l3_synth: depth decrease arriving before its trade is detected") {
    MatchingEngine eng(ecfg());
    L3Synth<MatchingEngine> s(eng, scfg(CancelModel::Uniform));
    s.on_event(bk(Side::Ask, 100, 10, kBatchLast, 1000));
    s.on_event(bk(Side::Ask, 100, 6, kBatchLast, 2000));  // the trade's effect, reported first
    s.on_event(tr(Aggressor::Buy, 100, 4, 1500));          // trade (exchange time 1500) arrives later
    CHECK(s.stats().dec_before_trade == 1);
    CHECK(s.stats().dec_before_trade_qty == 4);
    // phantom is now double-reduced: 10 - 4 (cancel) - 4 (trade) = 2 vs L2 6, explained drift
    CHECK(s.phantom_qty(Side::Ask, 100) == 2);
    CHECK(s.drift_qty() == 4);
    CHECK(s.unexplained_drift_qty() == 0);
    // the next update at the level re-adds the difference at the back
    s.on_event(bk(Side::Ask, 100, 6, kBatchLast, 2500));
    CHECK(s.stats().recon_readd == 1);
    CHECK(s.stats().recon_readd_qty == 4);
    // a normal trade (decrease after the trade) is not flagged
    s.on_event(tr(Aggressor::Buy, 100, 1, 3000));
    s.on_event(bk(Side::Ask, 100, 5, kBatchLast, 3001));
    CHECK(s.stats().dec_before_trade == 1);
}

TEST_CASE("l3_synth: trade through better stale levels, unfilled trades") {
    MatchingEngine eng(ecfg());
    L3Synth<MatchingEngine> s(eng, scfg(CancelModel::Uniform));
    s.on_event(bk(Side::Ask, 100, 5));
    s.on_event(bk(Side::Ask, 101, 5));
    s.on_event(tr(Aggressor::Buy, 101, 7));
    CHECK(s.stats().trade_through_qty == 5);
    CHECK(s.phantom_qty(Side::Ask, 100) == 0);
    CHECK(s.phantom_qty(Side::Ask, 101) == 3);
    s.on_event(tr(Aggressor::Sell, 90, 2));  // no bids at all
    CHECK(s.stats().trades_unfilled == 1);
    CHECK(s.stats().trade_unfilled_qty == 2);
    CHECK(s.unexplained_drift_qty() == 0);
}

TEST_CASE("l3_synth: phantom adds never trade against phantom liquidity (uncross)") {
    MatchingEngine eng(ecfg());
    L3Synth<MatchingEngine> s(eng, scfg(CancelModel::Uniform));
    s.on_event(bk(Side::Bid, 100, 5, 0));
    s.on_event(bk(Side::Bid, 99, 5, 0));
    std::vector<Fill> fills;
    auto cb = [&](const Fill& f) { fills.push_back(f); };
    s.on_event(bk(Side::Ask, 100, 3, 0), cb);  // price moved down within the batch
    CHECK(fills.empty());
    CHECK(s.stats().uncross_levels == 1);
    CHECK(s.stats().uncross_qty == 5);
    CHECK(eng.best_bid() == 99);
    CHECK(eng.best_ask() == 100);
    CHECK(s.unexplained_drift_qty() == 0);
    s.on_event(bk(Side::Bid, 100, 0), cb);  // the stale delete arrives
    CHECK(s.drift_qty() == 0);
    CHECK(fills.empty());
}

TEST_CASE("l3_synth: snapshot rebuild") {
    MatchingEngine eng(ecfg());
    L3Synth<MatchingEngine> s(eng, scfg(CancelModel::Back));
    s.on_event(bk(Side::Bid, 100, 10, kSnapshot));
    s.on_event(bk(Side::Bid, 99, 5, kSnapshot));
    s.on_event(bk(Side::Ask, 101, 4, kSnapshot));
    s.on_event(bk(Side::Ask, 102, 6, kSnapshot | kBatchLast));
    s.on_event(bk(Side::Bid, 98, 3));  // ends the first block
    eng.add_limit(1, Side::Bid, 99, 2, NoFill{}, kOwnerSelf);
    s.on_event(bk(Side::Bid, 99, 8));  // phantom 3 added behind us
    CHECK(queue(eng, Side::Bid, 99) == Q{5, -2, 3});
    CHECK(s.stats().snapshot_blocks == 1);
    // reconnect snapshot: bid 100 -> 12, bid 99 -> 6, ask 101 unchanged, ask 103 new;
    // bid 98 and ask 102 are absent and must be cleared when the block ends
    s.on_event(bk(Side::Bid, 100, 12, kSnapshot));
    s.on_event(bk(Side::Bid, 99, 6, kSnapshot));
    s.on_event(bk(Side::Ask, 101, 4, kSnapshot));
    s.on_event(bk(Side::Ask, 103, 2, kSnapshot | kBatchLast));
    CHECK(s.in_snapshot());
    CHECK(s.phantom_qty(Side::Bid, 98) == 3);  // not cleared before the block ends
    s.on_event(bk(Side::Ask, 104, 1));
    CHECK_FALSE(s.in_snapshot());
    CHECK(s.stats().snapshot_blocks == 2);
    CHECK(s.stats().snapshot_levels_cleared == 2);
    CHECK(s.phantom_qty(Side::Bid, 98) == 0);
    CHECK(s.phantom_qty(Side::Ask, 102) == 0);
    CHECK(s.phantom_qty(Side::Bid, 100) == 12);
    CHECK(s.phantom_qty(Side::Ask, 103) == 2);
    // our order keeps its relative position (back model removed the newest phantom 2)
    CHECK(queue(eng, Side::Bid, 99) == Q{5, -2, 1});
    CHECK(eng.level_count(Side::Bid) == 2);
    CHECK(eng.level_count(Side::Ask) == 3);
    CHECK(s.drift_qty() == 0);
    // finish() closes a trailing block
    s.on_event(bk(Side::Bid, 100, 1, kSnapshot | kBatchLast));
    s.finish();
    CHECK(eng.level_count(Side::Ask) == 0);
    CHECK(queue(eng, Side::Bid, 99) == Q{-2});
}

TEST_CASE("l3_synth on a synthetic day: zero unexplained drift, identical flow on v0") {
    SynthConfig sc;
    sc.seed = 7;
    sc.n_events = 60'000;
    sc.snapshot_depth = 100;
    sc.p_reconnect = 2e-3;
    const auto events = make_synthetic_events(sc);
    for (CancelModel m : {CancelModel::Uniform, CancelModel::Back, CancelModel::Front}) {
        CAPTURE(to_string(m));
        MatchingEngine::Config ec = ecfg();
        ec.window_ticks = 1 << 16;
        auto eng = std::make_unique<MatchingEngine>(ec);
        RefMatchingEngine ref(RefMatchingEngine::Config{ec.max_orders});
        L3Synth<MatchingEngine> s(*eng, scfg(m, 3));
        L3Synth<RefMatchingEngine> sr(ref, scfg(m, 3));
        std::vector<MeOp> ops, ops_ref;
        s.set_recorder(&ops);
        sr.set_recorder(&ops_ref);
        std::uint64_t nf = 0, nf_ref = 0;
        for (const Event& e : events) {
            s.on_event(e, [&](const Fill&) { ++nf; });
            sr.on_event(e, [&](const Fill&) { ++nf_ref; });
        }
        s.finish();
        sr.finish();
        const L3SynthStats& st = s.stats();
        CHECK(st.engine_errors == 0);
        CHECK(st.v_mismatch == 0);
        CHECK(st.batch_ends_unexplained == 0);
        CHECK(st.snapshot_blocks >= 2);
        CHECK(st.trade_events > 0);
        CHECK(st.phantom_adds > 0);
        CHECK(ops.size() > events.size() / 2);
        CHECK(nf == nf_ref);
        CHECK(ops.size() == ops_ref.size());
        bool same = ops.size() == ops_ref.size();
        for (std::size_t i = 0; same && i < ops.size(); ++i)
            same = ops[i].id == ops_ref[i].id && ops[i].qty == ops_ref[i].qty && ops[i].px == ops_ref[i].px &&
                   ops[i].type == ops_ref[i].type && ops[i].side == ops_ref[i].side;
        CHECK(same);
        CHECK(eng->order_count() == ref.order_count());
    }
}

TEST_CASE("l3_synth: A1-S1 cancel labels (10 ahead, us, 10 behind, decrease 5)") {
    auto ahead_after = [](CancelModel m) {
        MatchingEngine eng(ecfg());
        L3Synth<MatchingEngine> s(eng, scfg(m));
        s.on_event(bk(Side::Bid, 100, 10));
        eng.add_limit(1, Side::Bid, 100, 3, NoFill{}, kOwnerSelf);
        s.on_event(bk(Side::Bid, 100, 20));
        s.on_event(bk(Side::Bid, 100, 15));
        Qty ahead = 0;
        eng.for_each_order(Side::Bid, 100, [&](const OrderInfo& o) {
            if (o.owner) return false;
            ahead += o.qty;
            return true;
        });
        CHECK(s.phantom_qty(Side::Bid, 100) == 15);
        return ahead;
    };
    CHECK(ahead_after(CancelModel::Front) == 5);   // optimistic
    CHECK(ahead_after(CancelModel::Back) == 10);   // pessimistic
    const Qty u = ahead_after(CancelModel::Uniform);
    CHECK(u >= 5);
    CHECK(u <= 10);
}

TEST_CASE("l3_synth: A1-B3 placement puts part of an increase ahead of our order") {
    MatchingEngine eng(ecfg());
    L3Synth<MatchingEngine> s(eng, scfg(CancelModel::Uniform));
    std::vector<MeOp> ops;
    s.set_recorder(&ops);
    s.on_event(bk(Side::Ask, 100, 10));
    eng.add_limit(7, Side::Ask, 100, 2, NoFill{}, kOwnerSelf);
    s.apply_book(bk(Side::Ask, 100, 16), Placement{7, 4});  // +6: 4 ahead of us, 2 behind
    CHECK(queue(eng, Side::Ask, 100) == Q{10, 4, -2, 2});
    CHECK(s.stats().phantom_adds_ahead == 1);
    s.apply_book(bk(Side::Ask, 100, 18), Placement{7, 50});  // clamped to the increase
    CHECK(queue(eng, Side::Ask, 100) == Q{10, 4, 2, -2, 2});
    s.apply_book(bk(Side::Ask, 100, 19), Placement{999, 1});  // unknown order -> back
    CHECK(queue(eng, Side::Ask, 100) == Q{10, 4, 2, -2, 2, 1});
    CHECK(s.drift_qty() == 0);
    CHECK(s.stats().engine_errors == 0);
    // recorded AddBefore replays identically on v0 (with the same own order inserted)
    RefMatchingEngine ref;
    std::size_t i = 0;
    for (; i < ops.size() && ops[i].type != OpType::AddBefore; ++i) apply_op(ref, ops[i]);
    ref.add_limit(7, Side::Ask, 100, 2, NoFill{}, kOwnerSelf);
    for (; i < ops.size(); ++i) CHECK(apply_op(ref, ops[i]).status == Status::Ok);
    std::vector<Qty> rq;
    ref.for_each_order(Side::Ask, 100, [&](const OrderInfo& o) {
        rq.push_back(o.owner ? -o.qty : o.qty);
        return true;
    });
    CHECK(rq == queue(eng, Side::Ask, 100));
}

TEST_CASE("l3_synth: A1-S10 cancel draws are keyed on the market event, not on our orders") {
    // Arm A has an extra own order on another level; uniform draws at level 100 must match.
    auto run = [](bool extra_own) {
        MatchingEngine eng(ecfg());
        L3SynthConfig c = scfg(CancelModel::Uniform, 42);
        c.day = 20250101;
        L3Synth<MatchingEngine> s(eng, c);
        for (Qty x : {10, 20, 30, 40}) s.on_event(bk(Side::Bid, 100, x));
        if (extra_own) eng.add_limit(1, Side::Bid, 90, 5, NoFill{}, kOwnerSelf);
        s.on_event(bk(Side::Bid, 100, 23));
        return queue(eng, Side::Bid, 100);
    };
    CHECK(run(false) == run(true));
    CHECK(keyed_hash(1, 2, Side::Bid, 3, 4, 0) != keyed_hash(1, 2, Side::Ask, 3, 4, 0));
    CHECK(keyed_hash(1, 2, Side::Bid, 3, 4, 0) != keyed_hash(1, 2, Side::Bid, 3, 5, 0));
    CHECK(uniform_below(0, 10) == 0);
    CHECK(uniform_below(~0ull, 10) == 9);
    CHECK(uniform_below(0x8000000000000000ull, 10) == 5);
}

TEST_CASE("l3_synth: A1-B2 trades-first group order and last_depth_exch_ts") {
    std::vector<Event> ev;
    Event a = bk(Side::Ask, 100, 6, 0, 2000);
    Event t = tr(Aggressor::Buy, 100, 4, 1500);
    Event b = bk(Side::Bid, 99, 5, kBatchLast, 2000);
    a.local_ts_us = t.local_ts_us = b.local_ts_us = 5000;
    Event later = bk(Side::Ask, 101, 1, kBatchLast, 3000);
    later.local_ts_us = 6000;
    ev = {a, t, b, later};
    std::vector<int> order;
    for_each_trades_first(std::span<const Event>(ev), [&](const Event& e) {
        order.push_back(e.is_trade() ? 1 : (e.price_ticks == 100 ? 0 : (e.price_ticks == 99 ? 2 : 3)));
    });
    CHECK(order == std::vector<int>{1, 0, 2, 3});
    // trade-first gives the same fill quantity as if the trade had arrived first
    MatchingEngine eng(ecfg());
    L3Synth<MatchingEngine> s(eng, scfg(CancelModel::Uniform));
    s.on_event(bk(Side::Ask, 100, 10, kBatchLast, 1000));
    Qty filled = 0;
    for_each_trades_first(std::span<const Event>(ev), [&](const Event& e) {
        s.on_event(e, [&](const Fill& f) { filled += f.qty; });
    });
    CHECK(filled == 4);
    CHECK(s.phantom_qty(Side::Ask, 100) == 6);
    CHECK(s.stats().recon_exact == 1);
    CHECK(s.drift_qty() == 0);
    CHECK(s.last_depth_exch_ts(Side::Ask, 100) == 2000);
    CHECK(s.last_depth_exch_ts(Side::Ask, 555) == 0);
}

// The optimised engine holds phantom orders by reference, v0 holds them by id (M9). With our
// own orders resting, placed, rotated and cancelled in between, every queue must stay equal.
TEST_CASE("l3_synth: phantom orders by reference equal v0 with own orders in the book") {
    SynthConfig sc;
    sc.seed = 11;
    sc.n_events = 30'000;
    sc.snapshot_depth = 60;
    sc.p_reconnect = 1e-3;
    const auto events = make_synthetic_events(sc);
    for (CancelModel m : {CancelModel::Uniform, CancelModel::Back, CancelModel::Front}) {
        CAPTURE(to_string(m));
        MatchingEngine::Config ec = ecfg();
        ec.max_registered = 16;  // only our orders are in the id map
        MatchingEngine eng(ec);
        RefMatchingEngine ref(RefMatchingEngine::Config{ec.max_orders});
        L3Synth<MatchingEngine> s(eng, scfg(m, 3));
        L3Synth<RefMatchingEngine> r(ref, scfg(m, 3));
        OrderId own[2] = {0, 0}, next = 0;
        std::vector<Fill> fa, fb;
        std::uint64_t own_fills = 0;
        bool same = true;
        for (std::size_t i = 0; same && i < events.size(); ++i) {
            const Event& e = events[i];
            const int si = e.side & 1;
            OrderInfo a{}, b{};
            const bool live = own[si] != 0 && eng.get(own[si], a);
            REQUIRE(live == (own[si] != 0 && ref.get(own[si], b)));
            if (i % 97 == 0) {
                if (live) {
                    REQUIRE(eng.cancel(own[si]) == Status::Ok);
                    REQUIRE(ref.cancel(own[si]) == Status::Ok);
                }
                const Px px = si == 0 ? eng.best_bid() : eng.best_ask();
                if (valid_px(px) && px != kNoBid) {
                    own[si] = ++next;
                    eng.add_limit(next, static_cast<Side>(si), px, 5, NoFill{}, kOwnerSelf);
                    ref.add_limit(next, static_cast<Side>(si), px, 5, NoFill{}, kOwnerSelf);
                }
            } else if (live && i % 31 == 0) {
                const Qty ra = s.rotate_front_phantom(a.side, a.px, 7);
                REQUIRE(ra == r.rotate_front_phantom(a.side, a.px, 7));
            }
            fa.clear();
            fb.clear();
            const auto ga = [&](const Fill& f) { fa.push_back(f); };
            const auto gb = [&](const Fill& f) { fb.push_back(f); };
            if (e.is_book()) {
                const Placement pl{own[si], 3};
                s.apply_book(e, pl, ga);
                r.apply_book(e, pl, gb);
            } else {
                s.on_event(e, ga);
                r.on_event(e, gb);
            }
            same = fa == fb && eng.order_count() == ref.order_count();
            for (const Fill& f : fa) own_fills += f.maker_owner == kOwnerSelf;
            if (i % 500 == 0)
                for (Side sd : {Side::Bid, Side::Ask}) {
                    std::vector<OrderInfo> qa, qb;
                    eng.for_each_level(sd, [&](const LevelView& lv) {
                        eng.for_each_order(sd, lv.px, [&](const OrderInfo& o) { return qa.push_back(o), true; });
                        return true;
                    });
                    ref.for_each_level(sd, [&](const LevelView& lv) {
                        ref.for_each_order(sd, lv.px, [&](const OrderInfo& o) { return qb.push_back(o), true; });
                        return true;
                    });
                    same = same && qa == qb;
                }
        }
        CHECK(same);
        CHECK(own_fills > 0);
        CHECK(s.stats().phantom_adds_ahead > 0);
        CHECK(s.stats().phantom_adds_ahead == r.stats().phantom_adds_ahead);
        CHECK(s.stats().rotated_qty > 0);
        CHECK(s.stats().engine_errors == 0);
        CHECK(r.stats().engine_errors == 0);
        CHECK(s.stats().v_mismatch == 0);
    }
}
