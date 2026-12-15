#include <doctest/doctest.h>

#include <memory>
#include <vector>

#include "mmsim/matching_engine.hpp"
#include "mmsim/me_diff.hpp"
#include "mmsim/me_flow.hpp"

using namespace mmsim;

namespace {
// Small windows keep the optimised engine cheap in debug/ASan builds.
MatchingEngine::Config small_cfg(std::size_t max_orders = 4096, int window = 1 << 14) {
    MatchingEngine::Config c;
    c.window_ticks = window;
    c.max_orders = max_orders;
    c.far_reserve = 64;
    return c;
}

template <class E>
std::unique_ptr<E> make_engine(std::size_t max_orders = 4096);
template <>
std::unique_ptr<MatchingEngine> make_engine<MatchingEngine>(std::size_t max_orders) {
    return std::make_unique<MatchingEngine>(small_cfg(max_orders));
}
template <>
std::unique_ptr<RefMatchingEngine> make_engine<RefMatchingEngine>(std::size_t max_orders) {
    return std::make_unique<RefMatchingEngine>(RefMatchingEngine::Config{max_orders});
}

struct FillLog {
    std::vector<Fill> v;
    void operator()(const Fill& f) { v.push_back(f); }
};

template <class E>
std::vector<OrderId> fifo(const E& e, Side s, Px px) {
    std::vector<OrderId> ids;
    e.for_each_order(s, px, [&](const OrderInfo& o) {
        ids.push_back(o.id);
        return true;
    });
    return ids;
}

using Ids = std::vector<OrderId>;
}  // namespace

#define ENGINES MatchingEngine, RefMatchingEngine

TEST_CASE_TEMPLATE("empty book", E, ENGINES) {
    auto e = make_engine<E>();
    CHECK(e->best_bid() == kNoBid);
    CHECK(e->best_ask() == kNoAsk);
    CHECK(e->order_count() == 0);
    CHECK(e->level_count(Side::Bid) == 0);
    FillLog log;
    const ExecResult m = e->add_market(1, Side::Bid, 10, log);
    CHECK(m == ExecResult{Status::Ok, 0, 10});
    CHECK(e->add_market(2, Side::Ask, 10).remaining == 10);
    CHECK(e->add_ioc(3, Side::Bid, 100, 5) == ExecResult{Status::Ok, 0, 5});
    CHECK(log.v.empty());
    CHECK(e->cancel(42) == Status::UnknownId);
    CHECK(e->modify(42, 100, 5).status == Status::UnknownId);
    CHECK(e->level_qty(Side::Bid, 100) == 0);
    OrderInfo oi{};
    CHECK_FALSE(e->get(42, oi));
    CHECK(e->best_bid() == kNoBid);
    CHECK(e->best_ask() == kNoAsk);
}

TEST_CASE_TEMPLATE("resting adds and best prices", E, ENGINES) {
    auto e = make_engine<E>();
    CHECK(e->add_limit(1, Side::Bid, 100, 5) == ExecResult{Status::Ok, 0, 5});
    CHECK(e->add_limit(2, Side::Bid, 99, 7).status == Status::Ok);
    CHECK(e->add_limit(3, Side::Ask, 102, 4).status == Status::Ok);
    CHECK(e->add_limit(4, Side::Ask, 101, 6, NoFill{}, kOwnerSelf).status == Status::Ok);
    CHECK(e->best_bid() == 100);
    CHECK(e->best_ask() == 101);
    CHECK(e->level_qty(Side::Ask, 101) == 6);
    CHECK(e->level_own_qty(Side::Ask, 101) == 6);
    CHECK(e->level_own_qty(Side::Ask, 102) == 0);
    CHECK(e->order_count() == 4);
    CHECK(e->level_count(Side::Bid) == 2);
    OrderInfo oi{};
    REQUIRE(e->get(4, oi));
    CHECK(oi == OrderInfo{4, 6, 101, Side::Ask, kOwnerSelf});
    Level lv[4];
    REQUIRE(engine_levels(*e, Side::Bid, 4, lv) == 2);
    CHECK(lv[0] == Level{100, 5});
    CHECK(lv[1] == Level{99, 7});
}

TEST_CASE_TEMPLATE("crossing limit order fills at maker price and rests remainder", E, ENGINES) {
    auto e = make_engine<E>();
    e->add_limit(1, Side::Ask, 100, 10);
    FillLog log;
    // buy 4 @ 101 crosses the 100 ask: filled at 100
    CHECK(e->add_limit(2, Side::Bid, 101, 4, log) == ExecResult{Status::Ok, 4, 0});
    REQUIRE(log.v.size() == 1);
    CHECK(log.v[0] == Fill{1, 2, 4, 6, 100, Side::Ask, kOwnerExchange});
    CHECK(e->level_qty(Side::Ask, 100) == 6);
    OrderInfo oi{};
    CHECK_FALSE(e->get(2, oi));  // fully filled taker does not rest
    // buy 10 @ 100: fills 6, rests 4 at 100 -> best bid 100, ask side empty
    log.v.clear();
    CHECK(e->add_limit(3, Side::Bid, 100, 10, log) == ExecResult{Status::Ok, 6, 4});
    CHECK(log.v.size() == 1);
    CHECK(log.v[0].maker_remaining == 0);
    CHECK(e->best_ask() == kNoAsk);
    CHECK(e->best_bid() == 100);
    CHECK(e->level_qty(Side::Bid, 100) == 4);
    CHECK(e->order_count() == 1);
    // id 2 was never registered (fully filled) so it can be reused
    CHECK(e->add_limit(2, Side::Bid, 90, 1).status == Status::Ok);
}

TEST_CASE_TEMPLATE("sweep across several levels with partial fill of the last maker", E, ENGINES) {
    auto e = make_engine<E>();
    e->add_limit(1, Side::Ask, 100, 5);
    e->add_limit(2, Side::Ask, 101, 5);
    e->add_limit(3, Side::Ask, 101, 2);
    e->add_limit(4, Side::Ask, 102, 5);
    e->add_limit(5, Side::Ask, 105, 5);
    FillLog log;
    CHECK(e->add_limit(9, Side::Bid, 102, 14, log) == ExecResult{Status::Ok, 14, 0});
    REQUIRE(log.v.size() == 4);
    CHECK(log.v[0] == Fill{1, 9, 5, 0, 100, Side::Ask, 0});
    CHECK(log.v[1] == Fill{2, 9, 5, 0, 101, Side::Ask, 0});
    CHECK(log.v[2] == Fill{3, 9, 2, 0, 101, Side::Ask, 0});
    CHECK(log.v[3] == Fill{4, 9, 2, 3, 102, Side::Ask, 0});
    CHECK(e->best_ask() == 102);
    CHECK(e->level_qty(Side::Ask, 102) == 3);
    CHECK(e->level_count(Side::Ask) == 2);
    // limit stops the sweep: sell side analogue
    e->add_limit(10, Side::Bid, 99, 3);
    e->add_limit(11, Side::Bid, 97, 3);
    log.v.clear();
    CHECK(e->add_limit(12, Side::Ask, 98, 10, log) == ExecResult{Status::Ok, 3, 7});
    CHECK(log.v.size() == 1);
    CHECK(e->best_bid() == 97);
    CHECK(e->best_ask() == 98);
}

TEST_CASE_TEMPLATE("full fill empties a level and moves the best price", E, ENGINES) {
    auto e = make_engine<E>();
    e->add_limit(1, Side::Bid, 100, 5);
    e->add_limit(2, Side::Bid, 100, 5);
    e->add_limit(3, Side::Bid, 95, 5);
    FillLog log;
    CHECK(e->add_market(7, Side::Ask, 10, log) == ExecResult{Status::Ok, 10, 0});
    CHECK(log.v.size() == 2);
    CHECK(e->best_bid() == 95);
    CHECK(e->level_qty(Side::Bid, 100) == 0);
    CHECK(e->level_count(Side::Bid) == 1);
    // market larger than the book: remainder reported unfilled
    CHECK(e->add_market(8, Side::Ask, 50) == ExecResult{Status::Ok, 5, 45});
    CHECK(e->best_bid() == kNoBid);
    CHECK(e->order_count() == 0);
    // IOC limit
    e->add_limit(20, Side::Ask, 110, 5);
    e->add_limit(21, Side::Ask, 111, 5);
    CHECK(e->add_ioc(22, Side::Bid, 110, 8) == ExecResult{Status::Ok, 5, 3});
    CHECK(e->best_ask() == 111);
    CHECK(e->best_bid() == kNoBid);  // IOC remainder never rests
}

TEST_CASE_TEMPLATE("cancel: unknown, already filled, twice", E, ENGINES) {
    auto e = make_engine<E>();
    e->add_limit(1, Side::Bid, 100, 5);
    e->add_limit(2, Side::Bid, 101, 5);
    CHECK(e->cancel(3) == Status::UnknownId);
    CHECK(e->cancel(2) == Status::Ok);
    CHECK(e->best_bid() == 100);
    CHECK(e->cancel(2) == Status::UnknownId);
    e->add_market(9, Side::Ask, 5);  // fills id 1 completely
    CHECK(e->cancel(1) == Status::UnknownId);
    CHECK(e->order_count() == 0);
    CHECK(e->best_bid() == kNoBid);
    CHECK(e->stats().rejects == 3);
}

TEST_CASE_TEMPLATE("duplicate id and invalid quantity / price are rejected without side effects", E, ENGINES) {
    auto e = make_engine<E>();
    REQUIRE(e->add_limit(1, Side::Ask, 100, 5).status == Status::Ok);
    FillLog log;
    // a duplicate that would cross is rejected before matching
    CHECK(e->add_limit(1, Side::Bid, 100, 5, log).status == Status::DuplicateId);
    CHECK(log.v.empty());
    CHECK(e->level_qty(Side::Ask, 100) == 5);
    CHECK(e->add_limit(2, Side::Bid, 99, 0).status == Status::InvalidQty);
    CHECK(e->add_limit(2, Side::Bid, 99, -3).status == Status::InvalidQty);
    CHECK(e->add_limit(2, Side::Bid, 0, 3).status == Status::InvalidPrice);
    CHECK(e->add_limit(2, Side::Bid, -5, 3).status == Status::InvalidPrice);
    CHECK(e->add_limit(2, Side::Bid, kNoAsk, 3).status == Status::InvalidPrice);
    CHECK(e->add_market(2, Side::Bid, 0).status == Status::InvalidQty);
    CHECK(e->add_ioc(2, Side::Bid, 100, -1).status == Status::InvalidQty);
    CHECK(e->add_ioc(2, Side::Bid, 0, 1).status == Status::InvalidPrice);
    CHECK(e->modify(1, 100, 0).status == Status::InvalidQty);
    CHECK(e->modify(1, -1, 5).status == Status::InvalidPrice);
    // validation order: qty before id
    CHECK(e->modify(77, 100, 0).status == Status::InvalidQty);
    CHECK(e->order_count() == 1);
    CHECK(e->level_qty(Side::Ask, 100) == 5);
    CHECK(e->stats().rejects == 12);
}

TEST_CASE_TEMPLATE("FIFO within a level", E, ENGINES) {
    auto e = make_engine<E>();
    for (OrderId id = 1; id <= 5; ++id) e->add_limit(id, Side::Bid, 100, static_cast<Qty>(id));
    CHECK(fifo(*e, Side::Bid, 100) == Ids{1, 2, 3, 4, 5});
    CHECK(e->level_order_count(Side::Bid, 100) == 5);
    CHECK(e->cancel(3) == Status::Ok);  // middle
    CHECK(fifo(*e, Side::Bid, 100) == Ids{1, 2, 4, 5});
    CHECK(e->cancel(1) == Status::Ok);  // head
    CHECK(e->cancel(5) == Status::Ok);  // tail
    e->add_limit(6, Side::Bid, 100, 1);
    CHECK(fifo(*e, Side::Bid, 100) == Ids{2, 4, 6});
    FillLog log;
    e->add_market(9, Side::Ask, 5, log);  // 2 (2 lots) + 4 (3 of 4)
    REQUIRE(log.v.size() == 2);
    CHECK(log.v[0].maker_id == 2);
    CHECK(log.v[1].maker_id == 4);
    CHECK(log.v[1].maker_remaining == 1);
    CHECK(fifo(*e, Side::Bid, 100) == Ids{4, 6});
    CHECK(e->level_qty(Side::Bid, 100) == 2);
}

TEST_CASE_TEMPLATE("modify keeps or loses priority", E, ENGINES) {
    auto e = make_engine<E>();
    e->add_limit(1, Side::Ask, 100, 10);
    e->add_limit(2, Side::Ask, 100, 10);
    e->add_limit(3, Side::Ask, 100, 10);
    // reduce at the same price: keeps priority
    CHECK(e->modify(1, 100, 4) == ExecResult{Status::Ok, 0, 4});
    CHECK(fifo(*e, Side::Ask, 100) == Ids{1, 2, 3});
    CHECK(e->level_qty(Side::Ask, 100) == 24);
    // same qty, same price: no-op, keeps priority
    CHECK(e->modify(1, 100, 4).status == Status::Ok);
    CHECK(fifo(*e, Side::Ask, 100) == Ids{1, 2, 3});
    // increase: loses priority
    CHECK(e->modify(1, 100, 5) == ExecResult{Status::Ok, 0, 5});
    CHECK(fifo(*e, Side::Ask, 100) == Ids{2, 3, 1});
    CHECK(e->level_qty(Side::Ask, 100) == 25);
    // price change (even a smaller qty) loses priority
    CHECK(e->modify(2, 101, 1).status == Status::Ok);
    CHECK(fifo(*e, Side::Ask, 100) == Ids{3, 1});
    CHECK(fifo(*e, Side::Ask, 101) == Ids{2});
    CHECK(e->modify(2, 100, 1).status == Status::Ok);  // back to 100: at the back
    CHECK(fifo(*e, Side::Ask, 100) == Ids{3, 1, 2});
    CHECK(e->level_count(Side::Ask) == 1);
    // own flag survives a priority-losing modify
    e->add_limit(7, Side::Bid, 90, 3, NoFill{}, kOwnerSelf);
    CHECK(e->modify(7, 91, 4).status == Status::Ok);
    OrderInfo oi{};
    REQUIRE(e->get(7, oi));
    CHECK(oi.owner == kOwnerSelf);
    CHECK(e->level_own_qty(Side::Bid, 91) == 4);
    // modify to a crossing price trades like a new aggressive order
    FillLog log;
    CHECK(e->modify(7, 100, 16, log) == ExecResult{Status::Ok, 16, 0});
    REQUIRE(log.v.size() == 3);
    CHECK(log.v[0].maker_id == 3);
    CHECK(log.v[0].taker_id == 7);
    CHECK(log.v[2] == Fill{2, 7, 1, 0, 100, Side::Ask, 0});
    CHECK_FALSE(e->get(7, oi));
    CHECK(e->level_own_qty(Side::Bid, 91) == 0);
    CHECK(e->modify(7, 100, 1).status == Status::UnknownId);
}

TEST_CASE_TEMPLATE("own quantity is tracked through fills and cancels", E, ENGINES) {
    auto e = make_engine<E>();
    e->add_limit(1, Side::Bid, 100, 5);
    e->add_limit(2, Side::Bid, 100, 4, NoFill{}, kOwnerSelf);
    e->add_limit(3, Side::Bid, 100, 6);
    CHECK(e->level_own_qty(Side::Bid, 100) == 4);
    FillLog log;
    e->add_market(9, Side::Ask, 7, log);
    REQUIRE(log.v.size() == 2);
    CHECK(log.v[1].maker_owner == kOwnerSelf);
    CHECK(e->level_own_qty(Side::Bid, 100) == 2);
    CHECK(e->modify(2, 100, 1).status == Status::Ok);
    CHECK(e->level_own_qty(Side::Bid, 100) == 1);
    CHECK(e->cancel(2) == Status::Ok);
    CHECK(e->level_own_qty(Side::Bid, 100) == 0);
    CHECK(e->level_qty(Side::Bid, 100) == 6);
}

TEST_CASE_TEMPLATE("pool exhaustion", E, ENGINES) {
    auto e = make_engine<E>(4);
    for (OrderId id = 1; id <= 4; ++id) CHECK(e->add_limit(id, Side::Bid, 100 - static_cast<Px>(id), 1).status == Status::Ok);
    CHECK(e->add_limit(5, Side::Bid, 50, 1).status == Status::PoolFull);
    // checked before matching: even a fully marketable order is refused
    CHECK(e->add_limit(5, Side::Ask, 90, 1).status == Status::PoolFull);
    CHECK(e->order_count() == 4);
    // takers need no slot
    CHECK(e->add_market(6, Side::Ask, 1).filled == 1);
    CHECK(e->add_limit(5, Side::Bid, 50, 1).status == Status::Ok);
    CHECK(e->add_limit(7, Side::Bid, 50, 1).status == Status::PoolFull);
    CHECK(e->cancel(5) == Status::Ok);
    // modify within a full pool works (slot is recycled)
    CHECK(e->add_limit(7, Side::Bid, 50, 1).status == Status::Ok);
    CHECK(e->modify(7, 51, 3).status == Status::Ok);
    CHECK(e->order_count() == 4);
}

TEST_CASE("recentering and far levels (optimised engine vs v0)") {
    MatchingEngine a(small_cfg(1024, 4096));
    RefMatchingEngine b;
    std::string why;
    auto both_add = [&](OrderId id, Side s, Px px, Qty q) {
        const ExecResult ra = a.add_limit(id, s, px, q);
        const ExecResult rb = b.add_limit(id, s, px, q);
        CHECK(ra == rb);
    };
    both_add(1, Side::Bid, 100'000, 5);
    both_add(2, Side::Ask, 100'010, 5);
    const std::int64_t base0 = a.window_base();
    // far outside the 4096-tick window on both sides
    both_add(3, Side::Bid, 50'000, 7);
    both_add(4, Side::Ask, 125'000, 7);
    CHECK(a.far_level_count(Side::Bid) == 1);
    CHECK(a.far_level_count(Side::Ask) == 1);
    CHECK(a.stats().recenters == 0);
    CHECK(same_engine_state(a, b, &why));
    // move the market far up: cancel the near ask, bid above the window -> recenter
    CHECK(a.cancel(2) == Status::Ok);
    CHECK(b.cancel(2) == Status::Ok);
    CHECK(a.best_ask() == 125'000);  // served from the far store
    both_add(5, Side::Bid, 124'000, 2);
    CHECK(a.stats().recenters >= 1);
    CHECK(a.window_base() != base0);
    CHECK(a.best_bid() == 124'000);
    CHECK(a.far_level_count(Side::Ask) == 0);  // 125'000 moved into the ladder
    CHECK(a.far_level_count(Side::Bid) == 2);  // 100'000 and 50'000 are far now
    CHECK(same_engine_state(a, b, &why));
    // sweep everything with markets (crosses far + ladder levels)
    std::vector<Fill> fa, fb;
    const ExecResult ra = a.add_market(10, Side::Ask, 100, [&](const Fill& f) { fa.push_back(f); });
    const ExecResult rb = b.add_market(10, Side::Ask, 100, [&](const Fill& f) { fb.push_back(f); });
    CHECK(ra == rb);
    CHECK(fa == fb);
    CHECK(fa.size() == 3);
    CHECK(ra == ExecResult{Status::Ok, 14, 86});
    CHECK(a.best_bid() == kNoBid);
    CHECK(same_engine_state(a, b, &why));
    CHECK(a.cancel(4) == Status::Ok);
    CHECK(b.cancel(4) == Status::Ok);
    CHECK(same_engine_state(a, b, &why));
    INFO(why);
}

TEST_CASE("clear() empties the optimised engine") {
    MatchingEngine a(small_cfg());
    a.add_limit(1, Side::Bid, 100, 1);
    a.add_limit(2, Side::Ask, 10'000'000, 1);  // far
    a.clear();
    CHECK(a.order_count() == 0);
    CHECK(a.best_bid() == kNoBid);
    CHECK(a.best_ask() == kNoAsk);
    CHECK(a.level_count(Side::Ask) == 0);
    CHECK(a.add_limit(1, Side::Ask, 500, 1).status == Status::Ok);
    CHECK(a.best_ask() == 500);
}

TEST_CASE("randomized differential test: optimised vs v0") {
    // Debug-build share of the >= 10M-op differential run (the long run is
    // `mebench --diff`, release). Three flavours: default, small window with far orders
    // and mid jumps (far store + recentering), and invalid-op heavy with a tiny pool.
    std::uint64_t total = 0;
    SUBCASE("default flow") {
        for (std::uint64_t seed = 1; seed <= 3; ++seed) {
            FlowConfig fc;
            fc.seed = seed;
            fc.n_ops = 100'000;
            fc.p_invalid = 0.01;
            const auto ops = make_flow(fc);
            const DiffResult r = run_differential(ops, small_cfg(1 << 16, 1 << 14), 2000);
            INFO(r.first_error);
            CHECK(r.divergences == 0);
            CHECK(r.ops == fc.n_ops);
            CHECK(r.fills > 1000);
            total += r.ops;
        }
    }
    SUBCASE("small window, far orders, jumps") {
        for (std::uint64_t seed = 11; seed <= 12; ++seed) {
            FlowConfig fc;
            fc.seed = seed;
            fc.n_ops = 100'000;
            fc.p_far = 0.02;
            fc.far_offset = 20'000;
            fc.p_jump = 2e-4;
            fc.jump_ticks = 5'000;
            const auto ops = make_flow(fc);
            const DiffResult r = run_differential(ops, small_cfg(1 << 16, 4096), 2000);
            INFO(r.first_error);
            CHECK(r.divergences == 0);
            CHECK(r.recenters > 0);
            CHECK(r.far_levels > 0);
            total += r.ops;
        }
    }
    SUBCASE("tiny pool, many invalid ops") {
        FlowConfig fc;
        fc.seed = 21;
        fc.n_ops = 50'000;
        fc.p_invalid = 0.1;
        fc.target_live = 2000;
        const auto ops = make_flow(fc);
        const DiffResult r = run_differential(ops, small_cfg(256, 4096), 500);
        INFO(r.first_error);
        CHECK(r.divergences == 0);
        CHECK(r.rejects > 1000);
        total += r.ops;
    }
    MESSAGE("differential ops in this subcase: " << total);
}

TEST_CASE_TEMPLATE("add_before inserts ahead of a resting order", E, ENGINES) {
    auto e = make_engine<E>();
    e->add_limit(1, Side::Bid, 100, 5);
    e->add_limit(2, Side::Bid, 100, 3, NoFill{}, kOwnerSelf);
    CHECK(e->add_before(10, 2, 4) == Status::Ok);
    CHECK(fifo(*e, Side::Bid, 100) == Ids{1, 10, 2});
    CHECK(e->add_before(11, 1, 2) == Status::Ok);  // at the head
    CHECK(fifo(*e, Side::Bid, 100) == Ids{11, 1, 10, 2});
    CHECK(e->level_qty(Side::Bid, 100) == 14);
    CHECK(e->level_own_qty(Side::Bid, 100) == 3);
    CHECK(e->add_before(12, 99, 1) == Status::UnknownId);
    CHECK(e->add_before(10, 2, 1) == Status::DuplicateId);
    CHECK(e->add_before(12, 2, 0) == Status::InvalidQty);
    FillLog log;
    e->add_market(50, Side::Ask, 12, log);
    REQUIRE(log.v.size() == 4);
    CHECK(log.v[3].maker_id == 2);
    CHECK(log.v[3].qty == 1);
    CHECK(e->cancel(2) == Status::Ok);
    CHECK(e->best_bid() == kNoBid);
}

TEST_CASE("unregistered orders: matched like others, unknown to the id map, references expire") {
    MatchingEngine::Config c = small_cfg(1 << 12, 64);
    c.max_registered = 8;  // the map's own minimum
    MatchingEngine e(c);
    std::vector<MatchingEngine::OrderRef> refs;
    CHECK(e.add_unregistered(100, Side::Bid, 50, 10).remaining == 10);
    CHECK(e.add_limit(1, Side::Bid, 50, 4, NoFill{}, kOwnerSelf).remaining == 4);
    CHECK(e.add_unregistered(101, Side::Bid, 50, 6).remaining == 6);
    CHECK(e.add_before_unregistered(102, 1, 2) == Status::Ok);
    CHECK(e.add_before_unregistered(103, 101, 2) == Status::UnknownId);
    OrderInfo o{};
    CHECK_FALSE(e.get(100, o));
    CHECK(e.cancel(100) == Status::UnknownId);
    std::vector<OrderId> ids;
    e.for_each_ref(Side::Bid, 50, [&](MatchingEngine::OrderRef r, const OrderInfo& x) {
        refs.push_back(r);
        ids.push_back(x.id);
        return true;
    });
    CHECK(ids == std::vector<OrderId>{100, 102, 1, 101});
    e.reduce_ref(refs[0], 7);
    CHECK(e.level_qty(Side::Bid, 50) == 19);
    CHECK(e.add_before_ref(2, refs[3], 1, kOwnerSelf) == Status::Ok);
    CHECK(e.level_own_qty(Side::Bid, 50) == 5);
    std::vector<OrderId> hit;
    CHECK(e.add_ioc(900, Side::Ask, 50, 10, [&](const Fill& f) { hit.push_back(f.maker_id); }).filled == 10);
    CHECK(hit == std::vector<OrderId>{100, 102, 1});
    CHECK_FALSE(e.alive(refs[0], 100));
    CHECK(e.alive(refs[3], 101));
    e.add_unregistered(104, Side::Ask, 60, 1);  // may reuse a freed slot
    e.add_unregistered(105, Side::Ask, 60, 1);
    CHECK_FALSE(e.alive(refs[0], 100));
    e.cancel_ref(refs[3]);
    CHECK_FALSE(e.alive(refs[3], 101));
    CHECK(e.level_order_count(Side::Bid, 50) == 2);
    // A full id map refuses registered orders only.
    for (OrderId id = 10; e.add_limit(id, Side::Bid, 40, 1).status == Status::Ok;) ++id;
    CHECK(e.level_order_count(Side::Bid, 40) == 6);
    CHECK(e.add_unregistered(106, Side::Bid, 40, 1).status == Status::Ok);
}
