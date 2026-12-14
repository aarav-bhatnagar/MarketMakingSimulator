#include <doctest/doctest.h>

#include <cmath>
#include <vector>

#include "mmsim/order_book.hpp"
#include "mmsim/synth.hpp"

using namespace mmsim;

namespace {
Event book(Side s, Px px, Qty q, std::uint8_t flags = 0, Ts ts = 0) {
    Event e{};
    e.local_ts_us = ts;
    e.exch_ts_us = ts;
    e.qty_lots = q;
    e.price_ticks = px;
    e.type = static_cast<std::uint8_t>(EventType::Book);
    e.side = static_cast<std::uint8_t>(s);
    e.flags = flags;
    return e;
}
Event trade(Px px, Qty q) {
    Event e{};
    e.qty_lots = q;
    e.price_ticks = px;
    e.type = static_cast<std::uint8_t>(EventType::Trade);
    return e;
}

// Full-state comparison of OrderBook against RefBook.
bool same_book(const OrderBook& a, const RefBook& b, int depth) {
    if (a.best_bid() != b.best_bid() || a.best_ask() != b.best_ask()) return false;
    if (a.level_count(Side::Bid) != b.level_count(Side::Bid)) return false;
    if (a.level_count(Side::Ask) != b.level_count(Side::Ask)) return false;
    std::vector<Level> la(static_cast<std::size_t>(depth)), lb(static_cast<std::size_t>(depth));
    for (Side s : {Side::Bid, Side::Ask}) {
        const int na = a.levels(s, depth, la.data());
        const int nb = b.levels(s, depth, lb.data());
        if (na != nb) return false;
        for (int i = 0; i < na; ++i)
            if (!(la[static_cast<std::size_t>(i)] == lb[static_cast<std::size_t>(i)])) return false;
        if (a.depth_qty(s, 5) != b.depth_qty(s, 5)) return false;
    }
    return a.crossed() == b.crossed();
}
}  // namespace

TEST_CASE("empty book") {
    OrderBook ob;
    CHECK(ob.best_bid() == kNoBid);
    CHECK(ob.best_ask() == kNoAsk);
    CHECK(ob.empty(Side::Bid));
    CHECK_FALSE(ob.crossed());
    CHECK(std::isnan(ob.mid()));
    CHECK(std::isnan(ob.microprice()));
    Level lv[4];
    CHECK(ob.levels(Side::Bid, 4, lv) == 0);
    CHECK(ob.depth_qty(Side::Ask, 10) == 0);
    ob.apply(book(Side::Bid, 100, 0));  // delete on empty book
    CHECK(ob.stats().deletes_missing == 1);
}

TEST_CASE("snapshot builds the book; consecutive snapshot rows do not reset") {
    OrderBook ob;
    ob.apply(book(Side::Ask, 1003, 7, kSnapshot));
    ob.apply(book(Side::Ask, 1001, 5, kSnapshot));
    ob.apply(book(Side::Bid, 1000, 4, kSnapshot));
    ob.apply(book(Side::Bid, 998, 9, kSnapshot | kBatchLast));
    CHECK(ob.stats().snapshot_blocks == 1);
    CHECK(ob.stats().snapshot_rows == 4);
    CHECK(ob.best_bid() == 1000);
    CHECK(ob.best_ask() == 1001);
    CHECK(ob.best_bid_qty() == 4);
    CHECK(ob.best_ask_qty() == 5);
    CHECK(ob.level_count(Side::Bid) == 2);
    CHECK(ob.level_count(Side::Ask) == 2);
    CHECK(ob.mid() == doctest::Approx(1000.5));
    // microprice = (b*qa + a*qb)/(qa+qb) = (1000*5 + 1001*4)/9
    CHECK(ob.microprice() == doctest::Approx((1000.0 * 5 + 1001.0 * 4) / 9.0));
    CHECK(ob.spread() == 1);
}

TEST_CASE("snapshot after non-snapshot rows resets the book") {
    OrderBook ob;
    RefBook rb;
    const std::vector<Event> evs = {
        book(Side::Bid, 1000, 4, kSnapshot), book(Side::Ask, 1001, 5, kSnapshot | kBatchLast),
        book(Side::Bid, 999, 3), book(Side::Bid, 990, 2, kBatchLast),  // incremental
        trade(1001, 1),                                                 // trades never reset/touch
        book(Side::Bid, 1005, 1, kSnapshot), book(Side::Ask, 1007, 2, kSnapshot | kBatchLast),
    };
    for (const Event& e : evs) {
        ob.apply(e);
        rb.apply(e);
    }
    CHECK(ob.stats().snapshot_blocks == 2);
    CHECK(ob.stats().trade_events == 1);
    CHECK(ob.best_bid() == 1005);
    CHECK(ob.best_ask() == 1007);
    CHECK(ob.level_count(Side::Bid) == 1);  // 1000, 999, 990 gone
    CHECK(ob.qty_at(Side::Bid, 999) == 0);
    CHECK(same_book(ob, rb, 10));
}

TEST_CASE("trade rows inside a snapshot block do not end the block") {
    OrderBook ob;
    ob.apply(book(Side::Bid, 1000, 4, kSnapshot));
    ob.apply(trade(1000, 1));
    ob.apply(book(Side::Ask, 1001, 5, kSnapshot));
    CHECK(ob.stats().snapshot_blocks == 1);
    CHECK(ob.level_count(Side::Bid) == 1);
    CHECK(ob.level_count(Side::Ask) == 1);
}

TEST_CASE("level delete and delete of a non-existent level") {
    OrderBook ob;
    ob.set_level(Side::Bid, 100, 5);
    ob.set_level(Side::Bid, 99, 6);
    ob.set_level(Side::Ask, 102, 7);
    ob.set_level(Side::Bid, 100, 0);
    CHECK(ob.qty_at(Side::Bid, 100) == 0);
    CHECK(ob.level_count(Side::Bid) == 1);
    CHECK(ob.stats().deletes_missing == 0);
    ob.set_level(Side::Bid, 100, 0);  // already gone
    ob.set_level(Side::Ask, 50, 0);   // never existed
    CHECK(ob.stats().deletes_missing == 2);
    CHECK(ob.level_count(Side::Bid) == 1);
    CHECK(ob.level_count(Side::Ask) == 1);
    ob.set_level(Side::Bid, 99, 8);  // overwrite = new absolute size
    CHECK(ob.qty_at(Side::Bid, 99) == 8);
    ob.set_level(Side::Bid, 98, -3);  // invalid
    CHECK(ob.stats().invalid_events == 1);
    CHECK(ob.level_count(Side::Bid) == 1);
}

TEST_CASE("best price moves when the best level empties") {
    OrderBook ob;
    for (Px p : {100, 98, 95, 60}) ob.set_level(Side::Bid, p, 1);
    for (Px p : {101, 104, 140, 200}) ob.set_level(Side::Ask, p, 1);
    CHECK(ob.best_bid() == 100);
    ob.set_level(Side::Bid, 100, 0);
    CHECK(ob.best_bid() == 98);
    ob.set_level(Side::Bid, 98, 0);
    ob.set_level(Side::Bid, 95, 0);
    CHECK(ob.best_bid() == 60);  // crosses 64-tick bitmap words
    ob.set_level(Side::Bid, 60, 0);
    CHECK(ob.best_bid() == kNoBid);
    CHECK(ob.best_ask() == 101);
    ob.set_level(Side::Ask, 101, 0);
    CHECK(ob.best_ask() == 104);
    ob.set_level(Side::Ask, 104, 0);
    CHECK(ob.best_ask() == 140);
    ob.set_level(Side::Ask, 140, 0);
    CHECK(ob.best_ask() == 200);
    ob.set_level(Side::Ask, 200, 0);
    CHECK(ob.best_ask() == kNoAsk);
}

TEST_CASE("best scan across summary words (>4096 ticks apart)") {
    OrderBook ob(1 << 15);
    ob.set_level(Side::Bid, 100'000, 1);
    ob.set_level(Side::Bid, 100'000 - 9'000, 2);
    ob.set_level(Side::Ask, 100'001, 1);
    ob.set_level(Side::Ask, 100'001 + 9'000, 2);
    ob.set_level(Side::Bid, 100'000, 0);
    ob.set_level(Side::Ask, 100'001, 0);
    CHECK(ob.best_bid() == 91'000);
    CHECK(ob.best_ask() == 109'001);
}

TEST_CASE("depth queries") {
    OrderBook ob;
    RefBook rb;
    for (int i = 0; i < 20; ++i) {
        ob.set_level(Side::Bid, 1000 - 2 * i, 10 + i);
        rb.set_level(Side::Bid, 1000 - 2 * i, 10 + i);
        ob.set_level(Side::Ask, 1001 + 3 * i, 100 + i);
        rb.set_level(Side::Ask, 1001 + 3 * i, 100 + i);
    }
    Level lv[25];
    REQUIRE(ob.levels(Side::Bid, 3, lv) == 3);
    CHECK(lv[0] == Level{1000, 10});
    CHECK(lv[1] == Level{998, 11});
    CHECK(lv[2] == Level{996, 12});
    REQUIRE(ob.levels(Side::Ask, 2, lv) == 2);
    CHECK(lv[0] == Level{1001, 100});
    CHECK(lv[1] == Level{1004, 101});
    CHECK(ob.levels(Side::Ask, 25, lv) == 20);
    CHECK(ob.depth_qty(Side::Bid, 1) == 10);
    CHECK(ob.depth_qty(Side::Bid, 3) == 33);
    CHECK(ob.depth_qty(Side::Ask, 5) == 100 + 101 + 102 + 103 + 104);
    CHECK(ob.depth_qty(Side::Ask, 100) == 20 * 100 + 190);
    CHECK(ob.depth_qty(Side::Bid, 0) == 0);
    CHECK(same_book(ob, rb, 25));
}

TEST_CASE("crossed-book detection") {
    OrderBook ob;
    ob.set_level(Side::Bid, 100, 1);
    ob.set_level(Side::Ask, 101, 1);
    CHECK_FALSE(ob.crossed());
    ob.set_level(Side::Bid, 101, 1);
    CHECK(ob.crossed());  // locked counts as crossed
    ob.set_level(Side::Bid, 101, 0);
    ob.set_level(Side::Bid, 105, 1);
    CHECK(ob.crossed());
}

TEST_CASE("recentering when prices drift outside the window") {
    OrderBook ob(4096);  // margin 512 ticks
    RefBook rb;
    const std::int64_t base0 = [&] {
        ob.set_level(Side::Bid, 10'000, 5);
        rb.set_level(Side::Bid, 10'000, 5);
        ob.set_level(Side::Ask, 10'001, 5);
        rb.set_level(Side::Ask, 10'001, 5);
        return ob.window_base();
    }();
    CHECK(ob.stats().recenters == 0);
    // Walk the market up by 20'000 ticks, leaving resting levels behind.
    Px bid = 10'000;
    for (int step = 0; step < 2000; ++step) {
        const Px nb = bid + 10;
        ob.set_level(Side::Ask, nb + 1, 3);
        rb.set_level(Side::Ask, nb + 1, 3);
        ob.set_level(Side::Ask, bid + 1, 0);
        rb.set_level(Side::Ask, bid + 1, 0);
        ob.set_level(Side::Bid, nb, 2);
        rb.set_level(Side::Bid, nb, 2);
        bid = nb;
        REQUIRE(ob.best_bid() == rb.best_bid());
        REQUIRE(ob.best_ask() == rb.best_ask());
    }
    CHECK(ob.stats().recenters > 0);
    CHECK(ob.window_base() != base0);
    // the old levels far below now live in the far store and still show up in depth
    CHECK(ob.level_count(Side::Bid) == 2001);
    CHECK(same_book(ob, rb, 3000));
    // Jump down again by much more than the window.
    ob.set_level(Side::Ask, 5'000, 1);
    rb.set_level(Side::Ask, 5'000, 1);
    CHECK(ob.best_ask() == 5'000);
    CHECK(same_book(ob, rb, 3000));
}

TEST_CASE("far-level fallback") {
    OrderBook ob(4096);
    RefBook rb;
    auto both = [&](Side s, Px p, Qty q) {
        ob.set_level(s, p, q);
        rb.set_level(s, p, q);
    };
    both(Side::Bid, 50'000, 1);
    both(Side::Ask, 50'002, 1);
    const auto rec = ob.stats().recenters;
    // Levels far outside the window on both sides: far store, no recenter.
    both(Side::Bid, 10'000, 7);
    both(Side::Bid, 20'000, 8);
    both(Side::Ask, 90'000, 9);
    both(Side::Ask, 80'000, 6);
    CHECK(ob.stats().recenters == rec);
    CHECK(ob.stats().far_updates == 4);
    CHECK(ob.qty_at(Side::Bid, 10'000) == 7);
    CHECK(ob.level_count(Side::Bid) == 3);
    CHECK(same_book(ob, rb, 10));
    Level lv[3];
    REQUIRE(ob.levels(Side::Ask, 3, lv) == 3);
    CHECK(lv[1] == Level{80'000, 6});
    CHECK(lv[2] == Level{90'000, 9});
    // Remove the near levels: best falls back to the far store (then recenters there).
    both(Side::Bid, 50'000, 0);
    CHECK(ob.best_bid() == 20'000);
    both(Side::Ask, 50'002, 0);
    CHECK(ob.best_ask() == 80'000);
    CHECK(same_book(ob, rb, 10));
    both(Side::Bid, 20'000, 0);
    both(Side::Bid, 10'000, 0);
    both(Side::Bid, 10'000, 0);  // missing
    CHECK(ob.stats().deletes_missing == 1);
    CHECK(ob.best_bid() == kNoBid);
    CHECK(same_book(ob, rb, 10));
}

TEST_CASE("clear and reset") {
    OrderBook ob(4096);
    ob.set_level(Side::Bid, 100, 1);
    ob.set_level(Side::Bid, 100'000, 1);
    ob.clear();
    CHECK(ob.best_bid() == kNoBid);
    CHECK(ob.level_count(Side::Bid) == 0);
    ob.set_level(Side::Ask, 7, 2);
    CHECK(ob.best_ask() == 7);
    ob.reset();
    CHECK(ob.stats().far_updates == 0);
    CHECK(ob.empty(Side::Ask));
}

namespace {
void random_equivalence(int window, std::uint64_t seed, int n_ops, int price_span) {
    OrderBook ob(window, 16);  // tiny far reserve: growth path is exercised too
    RefBook rb;
    Rng rng(seed);
    std::int64_t center = 1'000'000;
    long long mismatches = 0;
    for (int op = 0; op < n_ops; ++op) {
        if (rng.chance(0.01)) center += rng.range(-50, 50);
        if (rng.chance(0.00005)) center += rng.chance(0.5) ? 3 * window : -3 * window;
        const double r = rng.uniform();
        Event e{};
        e.type = 0;
        if (r < 0.0002) {
            // a snapshot block of random levels
            const int k = static_cast<int>(rng.below(200));
            for (int j = 0; j < k; ++j) {
                const bool bid = rng.chance(0.5);
                const auto off = rng.range(0, price_span);
                const Event s = book(bid ? Side::Bid : Side::Ask,
                                     static_cast<Px>(bid ? center - 1 - off : center + 1 + off),
                                     static_cast<Qty>(1 + rng.below(100)), kSnapshot);
                ob.apply(s);
                rb.apply(s);
            }
            const Event end = book(Side::Bid, static_cast<Px>(center - 1), 1, kSnapshot | kBatchLast);
            ob.apply(end);
            rb.apply(end);
            continue;
        }
        if (r < 0.03) {
            const Event t = trade(static_cast<Px>(center), 1);
            ob.apply(t);
            rb.apply(t);
            continue;
        }
        const bool bid = rng.chance(0.5);
        std::int64_t off;
        if (rng.chance(0.02))
            off = rng.range(0, 8 * window);  // far
        else
            off = rng.range(-5, price_span);  // allow some crossing
        const Px px = static_cast<Px>(bid ? center - 1 - off : center + 1 + off);
        const Qty q = rng.chance(0.4) ? 0 : static_cast<Qty>(1 + rng.below(1000));
        const Event u = book(bid ? Side::Bid : Side::Ask, px, q, rng.chance(0.3) ? kBatchLast : 0);
        ob.apply(u);
        rb.apply(u);
        if (ob.best_bid() != rb.best_bid() || ob.best_ask() != rb.best_ask()) ++mismatches;
        if (op % 97 == 0 && !same_book(ob, rb, 10)) ++mismatches;
        if (op % 50'000 == 0 && !same_book(ob, rb, 1'000'000)) ++mismatches;
    }
    CHECK(mismatches == 0);
    CHECK(same_book(ob, rb, 1'000'000));
    CHECK(ob.stats().deletes_missing == rb.stats().deletes_missing);
    CHECK(ob.stats().snapshot_blocks == rb.stats().snapshot_blocks);
    CHECK(ob.stats().book_events == rb.stats().book_events);
    CHECK(ob.stats().recenters > 0);
    CHECK(ob.stats().far_updates > 0);
    MESSAGE("window " << window << ": recenters=" << ob.stats().recenters << " far_updates="
                      << ob.stats().far_updates << " deletes_missing=" << ob.stats().deletes_missing);
}
}  // namespace

TEST_CASE("randomized equivalence vs RefBook (1M ops, small window)") {
    random_equivalence(4096, 42, 1'000'000, 300);
}

TEST_CASE("randomized equivalence vs RefBook (500k ops, default window)") {
    random_equivalence(OrderBook::kDefaultWindow, 7, 500'000, 3000);
}

namespace {
void synthetic_day(int window, bool expect_recenter) {
    SynthConfig cfg;
    cfg.n_events = 300'000;
    cfg.p_jump = 2e-4;
    cfg.p_reconnect = 2e-4;
    cfg.seed = 99;
    const auto evs = make_synthetic_events(cfg);
    OrderBook ob(window);
    RefBook rb;
    long long bad = 0, checks = 0, crossed = 0;
    for (const Event& e : evs) {
        ob.apply(e);
        rb.apply(e);
        if (e.is_batch_last()) {
            ++checks;
            if (!same_book(ob, rb, 10)) ++bad;
            if (e.is_book() && ob.crossed()) ++crossed;
        }
    }
    CHECK(bad == 0);
    CHECK(checks > 10'000);
    CHECK(crossed == 0);  // the generator never leaves the book crossed at a batch end
    CHECK(ob.stats().snapshot_blocks >= 2);
    if (expect_recenter) CHECK(ob.stats().recenters >= 1);
    CHECK(ob.stats().deletes_missing == rb.stats().deletes_missing);
    CHECK(same_book(ob, rb, 1'000'000));
}
}  // namespace

TEST_CASE("synthetic day: OrderBook matches RefBook at every batch end") {
    SUBCASE("narrow window (recentering + far store)") { synthetic_day(1 << 15, true); }
    SUBCASE("default window") { synthetic_day(OrderBook::kDefaultWindow, false); }
}
