#include <doctest/doctest.h>

#include <cmath>
#include <cstring>
#include <numbers>
#include <vector>

#include "mmsim/features.hpp"
#include "mmsim/npy.hpp"
#include "mmsim/synth.hpp"

using namespace mmsim;

namespace {
constexpr Ts kDay = 1'733'011'200'000'000;  // 2024-12-01T00:00:00Z (multiple of every grid)
constexpr Ts kMs = 1000;
constexpr Ts kSec = 1'000'000;

Event bk(Ts ts, Side s, Px px, Qty q, std::uint8_t flags = kBatchLast) {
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
Event tr(Ts ts, Aggressor a, Px px, Qty q, std::uint8_t flags = kBatchLast) {
    Event e{};
    e.local_ts_us = ts;
    e.exch_ts_us = ts;
    e.qty_lots = q;
    e.price_ticks = px;
    e.type = static_cast<std::uint8_t>(EventType::Trade);
    e.side = static_cast<std::uint8_t>(a);
    e.flags = flags;
    return e;
}
// A snapshot block at ts: bids at bid_px - i, asks at ask_px + i, i < levels, given sizes.
void snapshot(std::vector<Event>& v, Ts ts, Px bid_px, Px ask_px, const std::vector<Qty>& bq,
              const std::vector<Qty>& aq) {
    for (std::size_t i = 0; i < bq.size(); ++i) v.push_back(bk(ts, Side::Bid, bid_px - static_cast<Px>(i), bq[i], kSnapshot));
    for (std::size_t i = 0; i < aq.size(); ++i) v.push_back(bk(ts, Side::Ask, ask_px + static_cast<Px>(i), aq[i], kSnapshot));
    v.back().flags |= kBatchLast;
}

struct Rows {
    std::vector<double> d;
    [[nodiscard]] std::size_t n() const { return d.size() / kNumCols; }
    [[nodiscard]] double at(std::size_t r, int c) const { return d[r * kNumCols + static_cast<std::size_t>(c)]; }
    // Row whose ts equals t; -1 if none.
    [[nodiscard]] long find(Ts t) const {
        for (std::size_t r = 0; r < n(); ++r)
            if (static_cast<Ts>(at(r, kColTs)) == t) return static_cast<long>(r);
        return -1;
    }
    [[nodiscard]] double get(Ts t, int c) const {
        const long r = find(t);
        REQUIRE(r >= 0);
        return at(static_cast<std::size_t>(r), c);
    }
};

Rows run(const std::vector<Event>& ev, FeatureConfig cfg = {}) { return Rows{compute_features(ev, cfg)}; }

// Synthetic batches are ~1 ms apart; stretch time so windows and grids see many rows.
std::vector<Event> stretched(std::vector<Event> ev, Ts factor) {
    const Ts t0 = ev.front().local_ts_us;
    for (Event& e : ev) e.local_ts_us = t0 + (e.local_ts_us - t0) * factor;
    return ev;
}

bool same_bits(const double* a, const double* b, std::size_t n) { return std::memcmp(a, b, n * sizeof(double)) == 0; }
}  // namespace

TEST_CASE("features: column contract") {
    CHECK(kNumCols == 25);
    CHECK(kColumnNames[0] == "ts_us");
    CHECK(kColumnNames[1] == "mid");
    CHECK(kColumnNames[2] == "valid");
    CHECK(kColumnNames[kColObi10] == "obi_10");
    CHECK(kColumnNames[kColMicroMinusMid] == "microprice_minus_mid_ticks");
    CHECK(kColumnNames[kColOfi100ms] == "ofi_100ms");
    CHECK(kColumnNames[kColTradeVol5s] == "trade_vol_5s");
    CHECK(kColumnNames[kColRvEwma] == "rv_ewma");
    CHECK(kColumnNames[kColRet30s] == "ret_30s");
    CHECK(kColumnNames[kNumCols - 1] == "tod_cos");
}

TEST_CASE("features: config checks") {
    CHECK(FeatureEngine::check_config(FeatureConfig{}).empty());
    FeatureConfig c;
    for (int g : {1, 10, 50, 100, 200, 250, 500, 1000}) {
        c.grid_ms = g;
        CHECK(FeatureEngine::check_config(c).empty());
    }
    for (int g : {0, -100, 300, 3000}) {
        c.grid_ms = g;
        CHECK_FALSE(FeatureEngine::check_config(c).empty());
    }
}

TEST_CASE("features: grid, inclusion of events at exactly t, exclusion of t+1us, pre-book rows") {
    std::vector<Event> ev;
    ev.push_back(tr(kDay + 50 * kMs, Aggressor::Buy, 1000, 5));  // before any book: skipped
    snapshot(ev, kDay + 250 * kMs, 1000, 1001, {10}, {10});       // book at 250 ms
    ev.push_back(bk(kDay + 300 * kMs, Side::Bid, 1000, 30));       // exactly on grid t=300ms
    ev.push_back(bk(kDay + 300 * kMs + 1, Side::Ask, 1001, 50));   // t + 1us: belongs to the next row
    ev.push_back(bk(kDay + 400 * kMs, Side::Ask, 1001, 70));
    const Rows r = run(ev);
    // Rows from the first grid time >= first event (100 ms) to the last grid time <= last event (400 ms).
    REQUIRE(r.n() == 4);
    CHECK(r.at(0, kColTs) == static_cast<double>(kDay + 100 * kMs));
    CHECK(r.at(3, kColTs) == static_cast<double>(kDay + 400 * kMs));
    CHECK(r.get(kDay + 100 * kMs, kColValid) == 0.0);
    CHECK(std::isnan(r.get(kDay + 100 * kMs, kColMid)));
    CHECK(std::isnan(r.get(kDay + 200 * kMs, kColObi1)));
    CHECK(r.get(kDay + 200 * kMs, kColTradeCount5s) == 0.0);  // pre-book trade skipped
    // t = 300 ms sees the bid update at exactly 300 ms but not the ask update at 300 ms + 1 us.
    CHECK(r.get(kDay + 300 * kMs, kColObi1) == doctest::Approx((30.0 - 10.0) / 40.0));
    CHECK(r.get(kDay + 400 * kMs, kColObi1) == doctest::Approx((30.0 - 70.0) / 100.0));

    FeatureEngine fe;
    std::vector<double> rows;
    fe.process(ev, [&](const double* x) { rows.insert(rows.end(), x, x + kNumCols); });
    fe.finish([&](const double* x) { rows.insert(rows.end(), x, x + kNumCols); });
    CHECK(fe.stats().trades_skipped_pre_book == 1);
    CHECK(fe.stats().samples_mid_batch == 0);
    CHECK(fe.stats().first_book_ts_us == kDay + 250 * kMs);
    CHECK(fe.warmup_end_ts() == kDay + 30'300 * kMs);  // 250 ms + 30 s rounded up to the grid
}

TEST_CASE("features: book features (mid, valid, OBI, microprice, spread)") {
    std::vector<Event> ev;
    // bids 1000..991 with sizes 1..10, asks 1003..1012 with sizes 2,4,...,20
    std::vector<Qty> bq, aq;
    for (int i = 0; i < 10; ++i) {
        bq.push_back(i + 1);
        aq.push_back(2 * (i + 1));
    }
    bq.push_back(1000);  // 11th level: outside obi_10
    snapshot(ev, kDay + 10 * kMs, 1000, 1003, bq, aq);
    ev.push_back(bk(kDay + 100 * kMs, Side::Bid, 500, 1));  // far level, irrelevant
    FeatureConfig cfg;
    cfg.tick_size = 0.1;
    const Rows r = run(ev, cfg);
    const Ts t = kDay + 100 * kMs;
    CHECK(r.get(t, kColValid) == 1.0);
    CHECK(r.get(t, kColMid) == doctest::Approx(1001.5 * 0.1));
    CHECK(r.get(t, kColMid) == static_cast<double>(2003) * 0.5 * 0.1);  // exact formula
    CHECK(r.get(t, kColSpread) == 3.0);
    auto obi = [&](int n) {
        double b = 0, a = 0;
        for (int i = 0; i < n; ++i) {
            b += i + 1;
            a += 2 * (i + 1);
        }
        return (b - a) / (b + a);
    };
    CHECK(r.get(t, kColObi1) == doctest::Approx(obi(1)));
    CHECK(r.get(t, kColObi3) == doctest::Approx(obi(3)));
    CHECK(r.get(t, kColObi5) == doctest::Approx(obi(5)));
    CHECK(r.get(t, kColObi10) == doctest::Approx(obi(10)));
    // microprice = (b*qa + a*qb)/(qa+qb) = (1000*2 + 1003*1)/3 = 1001.0; mid 1001.5 -> -0.5
    CHECK(r.get(t, kColMicroMinusMid) == doctest::Approx(-0.5));

    // A side with fewer than n levels: OBI uses what exists. One-sided book: invalid, NaN mid.
    std::vector<Event> ev2;
    snapshot(ev2, kDay + 10 * kMs, 1000, 1001, {4}, {1, 1, 1, 1, 1});
    ev2.push_back(bk(kDay + 150 * kMs, Side::Bid, 1000, 0));  // bid side now empty
    ev2.push_back(bk(kDay + 200 * kMs, Side::Ask, 1005, 1));
    const Rows r2 = run(ev2);
    CHECK(r2.get(kDay + 100 * kMs, kColObi10) == doctest::Approx((4.0 - 5.0) / 9.0));
    CHECK(r2.get(kDay + 200 * kMs, kColValid) == 0.0);
    CHECK(std::isnan(r2.get(kDay + 200 * kMs, kColMid)));
    CHECK(std::isnan(r2.get(kDay + 200 * kMs, kColSpread)));
}

TEST_CASE("features: OFI (Cont-Kukanov-Stoikov) per book batch end, normalised, exact windows") {
    std::vector<Event> ev;
    snapshot(ev, kDay + 1 * kMs, 100, 101, {10}, {10});
    // batch 1 @ 1.05 s: bid size 10 -> 14 (same price): e = +14 - 10 = +4; depth 14 + 10 = 24
    ev.push_back(bk(kDay + 1050 * kMs, Side::Bid, 100, 14));
    // batch 2 @ 1.08 s, two rows: transient row then final; only the batch end counts.
    //   new ask level 100.5? no: new bid at 101 is impossible (crosses). Ask improves to... keep simple:
    //   ask 101 size 10 -> 3 then 6 (one batch): e = -(6) + 10 = +4 (a' == a): -qa' + qa = -6 + 10
    ev.push_back(bk(kDay + 1080 * kMs, Side::Ask, 101, 3, 0));
    ev.push_back(bk(kDay + 1080 * kMs, Side::Ask, 101, 6, kBatchLast));
    // batch 3 @ 1.5 s: best bid removed -> b' = 99 (size 0 -> level absent): need level 99 first
    ev.push_back(bk(kDay + 1200 * kMs, Side::Bid, 99, 5));  // deeper level: e = 0 (b,a unchanged, sizes same)
    ev.push_back(bk(kDay + 1500 * kMs, Side::Bid, 100, 0));  // b' = 99 < b: e = -qb = -14; depth 5 + 6
    // trade-only and far-away updates to extend time
    ev.push_back(bk(kDay + 7000 * kMs, Side::Bid, 50, 1));  // deep: e = 0
    const Rows r = run(ev);
    auto ofi = [](double sum_e, double n, double sum_depth) { return 2.0 * n * sum_e / sum_depth; };
    // at 1.1 s: 100 ms window (1.0, 1.1] holds batches @1.05 (e=4, d=24) and @1.08 (e=4, d=14+6=20)
    CHECK(r.get(kDay + 1100 * kMs, kColOfi100ms) == doctest::Approx(ofi(8, 2, 44)));
    CHECK(r.get(kDay + 1100 * kMs, kColOfi1s) == doctest::Approx(ofi(8, 2, 44)));
    // at 1.2 s: 100 ms window (1.1, 1.2] holds the deep update @1.2 (e=0, d=20)
    CHECK(r.get(kDay + 1200 * kMs, kColOfi100ms) == 0.0);
    CHECK(r.get(kDay + 1300 * kMs, kColOfi100ms) == 0.0);  // empty window
    // at 1.5 s: 1 s window (0.5, 1.5]: e = 4 + 4 + 0 - 14 = -6, n = 4, depth 24 + 20 + 20 + 11
    CHECK(r.get(kDay + 1500 * kMs, kColOfi1s) == doctest::Approx(ofi(-6, 4, 75)));
    CHECK(r.get(kDay + 1500 * kMs, kColOfi100ms) == doctest::Approx(ofi(-14, 1, 11)));
    // 1 s window at 2.05 s is (1.05, 2.05]: batch @1.05 has left (boundary is exclusive)
    CHECK(r.get(kDay + 2100 * kMs, kColOfi1s) == doctest::Approx(ofi(-14, 2, 31)));
    CHECK(r.get(kDay + 2000 * kMs, kColOfi1s) == doctest::Approx(ofi(-6, 4, 75)));
    // 5 s window at 6.0 s is (1.0, 6.0]: all four
    CHECK(r.get(kDay + 6000 * kMs, kColOfi5s) == doctest::Approx(ofi(-6, 4, 75)));
    CHECK(r.get(kDay + 6400 * kMs, kColOfi5s) == doctest::Approx(ofi(-14, 1, 11)));  // (1.4, 6.4]
    CHECK(r.get(kDay + 6500 * kMs, kColOfi5s) == 0.0);                               // (1.5, 6.5]: empty
    CHECK(r.get(kDay + 7000 * kMs, kColOfi5s) == 0.0);                               // deep update only

    // Price moves: bid up (b' > b): e = +qb'; ask down (a' < a): e = -qa'.
    std::vector<Event> ev2;
    snapshot(ev2, kDay + 1 * kMs, 100, 105, {10}, {10});
    ev2.push_back(bk(kDay + 50 * kMs, Side::Bid, 101, 7));  // e = +7
    ev2.push_back(bk(kDay + 60 * kMs, Side::Ask, 104, 3));  // e = -3
    ev2.push_back(bk(kDay + 70 * kMs, Side::Ask, 104, 0));  // ask back up to 105 (a' > a): e = +qa = +3
    ev2.push_back(bk(kDay + 100 * kMs, Side::Bid, 50, 1));  // deep: e = 0, depth 17
    const Rows r2 = run(ev2);
    CHECK(r2.get(kDay + 100 * kMs, kColOfi100ms) == doctest::Approx(ofi(7, 4, (7 + 10) + (7 + 3) + (7 + 10) + (7 + 10))));
}

TEST_CASE("features: trade flow windows (tfi, count, volume) with exclusive left edge") {
    std::vector<Event> ev;
    snapshot(ev, kDay, 100, 101, {10}, {10});
    ev.push_back(tr(kDay + 500 * kMs, Aggressor::Buy, 101, 3));
    ev.push_back(tr(kDay + 500 * kMs, Aggressor::Buy, 101, 2));  // same batch
    ev.push_back(tr(kDay + 900 * kMs, Aggressor::Sell, 100, 4));
    ev.push_back(tr(kDay + 1500 * kMs, Aggressor::Sell, 100, 1));
    ev.push_back(bk(kDay + 40'000 * kMs, Side::Bid, 90, 1));
    const Rows r = run(ev);
    // t = 1.0 s: (0, 1.0]: buy 5, sell 4, 3 trades
    CHECK(r.get(kDay + 1000 * kMs, kColTfi1s) == doctest::Approx(1.0 / 9.0));
    CHECK(r.get(kDay + 1000 * kMs, kColTradeCount1s) == 3.0);
    CHECK(r.get(kDay + 1000 * kMs, kColTradeVol1s) == 9.0);
    // t = 1.5 s: (0.5, 1.5]: the 0.5 s trades are out (exclusive), sell 4 + 1
    CHECK(r.get(kDay + 1500 * kMs, kColTfi1s) == -1.0);
    CHECK(r.get(kDay + 1500 * kMs, kColTradeCount1s) == 2.0);
    CHECK(r.get(kDay + 1500 * kMs, kColTradeVol5s) == 10.0);
    CHECK(r.get(kDay + 1500 * kMs, kColTradeCount5s) == 4.0);
    CHECK(r.get(kDay + 1500 * kMs, kColTfi5s) == doctest::Approx(0.0));
    CHECK(r.get(kDay + 3000 * kMs, kColTfi1s) == 0.0);  // no trades
    CHECK(r.get(kDay + 30'000 * kMs, kColTfi30s) == doctest::Approx(0.0));        // (0, 30]: all
    CHECK(r.get(kDay + 30'500 * kMs, kColTfi30s) == doctest::Approx(-1.0));       // buys at 0.5 s out
    CHECK(r.get(kDay + 31'500 * kMs, kColTfi30s) == 0.0);                          // all out
}

TEST_CASE("features: returns, realised vol, time of day") {
    std::vector<Event> ev;
    snapshot(ev, kDay + 6 * 3600 * kSec, 1000, 1002, {5}, {5});  // 06:00 UTC, s = 2002
    // move the mid every second: s(k) = 2002 + 2k for k = 1..40 (bid and ask both +1)
    for (int k = 1; k <= 40; ++k) {
        const Ts ts = kDay + 6 * 3600 * kSec + k * kSec - 7 * kMs;
        ev.push_back(bk(ts, Side::Bid, 1000 + k, 5, 0));
        ev.push_back(bk(ts, Side::Bid, 1000 + k - 1, 0, kBatchLast));
        ev.push_back(bk(ts + 1, Side::Ask, 1002 + k, 5, 0));
        ev.push_back(bk(ts + 1, Side::Ask, 1002 + k - 1, 0, kBatchLast));
    }
    const Rows r = run(ev);
    const Ts t0 = kDay + 6 * 3600 * kSec;
    auto s_at = [](int k) { return 2002.0 + 2.0 * k; };  // s at t0 + k s (+ up to 0.9 s)
    CHECK(r.get(t0 + 10 * kSec, kColRet1s) == doctest::Approx(std::log(s_at(10) / s_at(9))));
    CHECK(r.get(t0 + 10 * kSec, kColRet5s) == doctest::Approx(std::log(s_at(10) / s_at(5))));
    CHECK(std::isnan(r.get(t0 + 10 * kSec, kColRet30s)));  // t - 30 s is before the book
    CHECK(r.get(t0 + 35 * kSec, kColRet30s) == doctest::Approx(std::log(s_at(35) / s_at(5))));
    CHECK(r.get(t0 + 10 * kSec + 500 * kMs, kColRet1s) == doctest::Approx(std::log(s_at(10) / s_at(9))));
    // tod at 06:00 = quarter day
    CHECK(r.get(t0, kColTodSin) == doctest::Approx(1.0));
    CHECK(r.get(t0, kColTodCos) == doctest::Approx(0.0).epsilon(1e-12));
    // rv: replicate the debiased EWMA over grid-step returns
    const double lam = std::pow(0.5, 100.0 / 30000.0);
    double S = 0, W = 0;
    double prev = std::nan("");
    double rv_expect = std::nan("");
    for (std::size_t i = 0; i < r.n(); ++i) {
        const double sm = r.at(i, kColValid) == 1.0 ? r.at(i, kColMid) * 2.0 : std::nan("");
        if (!std::isnan(sm) && !std::isnan(prev)) {
            const double x = std::log(sm / prev);
            S = lam * S + x * x;
            W = lam * W + 1.0;
        }
        prev = sm;
        rv_expect = W > 0 ? std::sqrt(S / W * 10.0) : std::nan("");
        if (std::isnan(rv_expect))
            CHECK(std::isnan(r.at(i, kColRvEwma)));
        else
            CHECK(r.at(i, kColRvEwma) == doctest::Approx(rv_expect));
    }
    CHECK(rv_expect > 0.0);
}

TEST_CASE("features: snapshot reset clears windows, records the gap, masks gap rows, detects duplicates") {
    std::vector<Event> ev;
    snapshot(ev, kDay + 1 * kMs, 100, 101, {10, 10}, {10, 10});
    ev.push_back(tr(kDay + 500 * kMs, Aggressor::Buy, 101, 4));
    ev.push_back(bk(kDay + 600 * kMs, Side::Bid, 100, 20));      // OFI +10
    ev.push_back(bk(kDay + 2000 * kMs, Side::Ask, 102, 5));      // last diff row before the gap
    // reconnect: no book rows from 2.0 s to 3.55 s; then a mid-day snapshot at a different price
    ev.push_back(tr(kDay + 2500 * kMs, Aggressor::Sell, 100, 1));
    snapshot(ev, kDay + 3550 * kMs, 200, 201, {30, 30}, {1, 1});
    ev.push_back(bk(kDay + 3600 * kMs, Side::Bid, 200, 31));     // OFI +1 (post reset)
    ev.push_back(tr(kDay + 3650 * kMs, Aggressor::Sell, 200, 2));
    ev.push_back(bk(kDay + 6000 * kMs, Side::Bid, 10, 1));

    FeatureEngine fe;
    std::vector<double> rows;
    auto sink = [&](const double* x) { rows.insert(rows.end(), x, x + kNumCols); };
    fe.process(ev, sink);
    fe.finish(sink);
    Rows r{rows};
    CHECK(fe.stats().snapshot_blocks == 2);
    CHECK(fe.stats().window_resets == 2);
    REQUIRE(fe.gaps().size() == 1);
    CHECK(fe.gaps()[0].first == kDay + 2000 * kMs);
    CHECK(fe.gaps()[0].second == kDay + 3550 * kMs);
    REQUIRE(fe.reset_refill_end_ts().size() == 1);
    CHECK(fe.reset_refill_end_ts()[0] == kDay + 33'600 * kMs);
    // Before the reset: flow in the windows.
    CHECK(r.get(kDay + 2000 * kMs, kColTradeCount5s) == 1.0);
    CHECK(r.get(kDay + 2000 * kMs, kColOfi5s) != 0.0);
    CHECK(r.get(kDay + 3000 * kMs, kColTradeCount5s) == 2.0);  // the sell during the gap is counted causally
    // After the reset: windows were cleared; no OFI increment across the reset; only post-reset flow.
    const Ts ta = kDay + 3600 * kMs;
    CHECK(r.get(ta, kColValid) == 1.0);
    CHECK(r.get(ta, kColMid) == doctest::Approx(200.5));
    CHECK(r.get(ta, kColTradeCount5s) == 0.0);
    CHECK(r.get(ta, kColOfi5s) == doctest::Approx(2.0 * 1 * 1 / (31.0 + 1.0)));
    CHECK(r.get(kDay + 3700 * kMs, kColTradeCount5s) == 1.0);
    CHECK(r.get(kDay + 3700 * kMs, kColTfi5s) == -1.0);
    CHECK(std::isnan(r.get(ta, kColRet1s)));  // no return reaches back across the reset
    CHECK(std::isnan(r.get(kDay + 4500 * kMs, kColRet1s)));
    CHECK(r.get(kDay + 4600 * kMs, kColRet1s) == 0.0);  // 3.6 -> 4.6 s, both post reset
    CHECK(std::isnan(r.get(ta, kColRvEwma)));           // first post-reset sample: no return yet
    CHECK(r.get(kDay + 3700 * kMs, kColRvEwma) == 0.0);

    // Causal engine: rows inside the gap are still valid=1; the offline mask sets them to 0.
    CHECK(r.get(kDay + 2100 * kMs, kColValid) == 1.0);
    const std::uint64_t masked = fe.apply_gap_mask(rows);
    Rows m{rows};
    CHECK(masked == 15);  // 2.1 .. 3.5 s
    CHECK(m.get(kDay + 2000 * kMs, kColValid) == 1.0);  // gap start: state still current
    CHECK(m.get(kDay + 2100 * kMs, kColValid) == 0.0);
    CHECK(m.get(kDay + 3500 * kMs, kColValid) == 0.0);
    CHECK(m.get(kDay + 3600 * kMs, kColValid) == 1.0);
    CHECK(fe.stats().dup_snapshot_blocks == 0);

    // Two snapshots merged into one block (no diff row between) -> duplicate (side, px) rows.
    std::vector<Event> ev2;
    snapshot(ev2, kDay + 1 * kMs, 100, 101, {10, 10}, {10, 10});
    snapshot(ev2, kDay + 2 * kMs, 100, 101, {11, 11}, {12, 12});
    ev2.push_back(bk(kDay + 300 * kMs, Side::Bid, 100, 5));
    FeatureEngine fe2;
    fe2.process(ev2, [](const double*) {});
    CHECK(fe2.stats().snapshot_blocks == 1);
    CHECK(fe2.stats().dup_snapshot_blocks == 1);
    CHECK(fe2.stats().dup_snapshot_rows == 4);
}

TEST_CASE("features: time gaps longer than the longest window expire everything") {
    std::vector<Event> ev;
    snapshot(ev, kDay, 100, 101, {10}, {10});
    ev.push_back(tr(kDay + 100 * kMs, Aggressor::Buy, 101, 4));
    ev.push_back(tr(kDay + 100 * kSec, Aggressor::Buy, 101, 1));
    FeatureEngine fe;
    std::vector<double> rows;
    fe.process(ev, [&](const double* x) { rows.insert(rows.end(), x, x + kNumCols); });
    fe.finish([&](const double* x) { rows.insert(rows.end(), x, x + kNumCols); });
    Rows r{rows};
    CHECK(r.get(kDay + 30 * kSec, kColTfi30s) == 1.0);
    CHECK(r.get(kDay + 30'100 * kMs, kColTfi30s) == 0.0);
    CHECK(r.get(kDay + 100 * kSec, kColTradeCount1s) == 1.0);
    CHECK(r.get(kDay + 100 * kSec, kColTradeVol5s) == 1.0);
    CHECK(r.n() == 1001);
}

TEST_CASE("features: other grids agree with the 100 ms grid on shared timestamps") {
    SynthConfig sc;
    sc.n_events = 200'000;
    sc.seed = 11;
    const auto ev = stretched(make_synthetic_events(sc), 20);
    const Rows base = run(ev);
    for (int g : {50, 500}) {
        FeatureConfig cfg;
        cfg.grid_ms = g;
        const Rows o = run(ev, cfg);
        int compared = 0;
        for (std::size_t i = 0; i < o.n(); ++i) {
            const long j = base.find(static_cast<Ts>(o.at(i, kColTs)));
            if (j < 0) continue;
            ++compared;
            // every column except rv_ewma (it depends on the grid step) is grid-independent
            for (int c = 0; c < kNumCols; ++c) {
                if (c == kColRvEwma) continue;
                const double a = o.at(i, c), b = base.at(static_cast<std::size_t>(j), c);
                CHECK(((std::isnan(a) && std::isnan(b)) || a == b));
            }
        }
        CHECK(compared > 100);
    }
}

TEST_CASE("features: NO LOOKAHEAD - perturbing or deleting events after T leaves rows <= T bit-identical") {
    SynthConfig sc;
    sc.n_events = 400'000;
    sc.seed = 7;
    sc.p_reconnect = 5e-4;  // several mid-day resets inside the sequence
    const std::vector<Event> ev = stretched(make_synthetic_events(sc), 20);
    REQUIRE(ev.size() > 1000);
    const std::vector<double> base = compute_features(ev);
    const std::size_t nb = base.size() / kNumCols;
    REQUIRE(nb > 1000);
    const Ts first = ev.front().local_ts_us, last = ev.back().local_ts_us;

    Rng rng(123);
    int checked_rows = 0;
    for (int trial = 0; trial < 12; ++trial) {
        // T on the grid (rows exist at T) for odd trials, off-grid for even ones.
        Ts T = first + static_cast<Ts>(rng.below(static_cast<std::uint64_t>(last - first)));
        if (trial % 2) T = T / 100'000 * 100'000;
        CAPTURE(T);
        // rows with ts <= T in the base run
        std::size_t keep = 0;
        while (keep < nb && static_cast<Ts>(base[keep * kNumCols]) <= T) ++keep;

        for (int mode = 0; mode < 4; ++mode) {
            CAPTURE(mode);
            std::vector<Event> p;
            p.reserve(ev.size() + 8);
            std::size_t cut = 0;
            while (cut < ev.size() && ev[cut].local_ts_us <= T) p.push_back(ev[cut++]);
            // A1-S5: a book row AND a trade at exactly T + 1 us (both must not reach row T).
            Event b1 = bk(T + 1, Side::Ask, ev[cut > 0 ? cut - 1 : 0].price_ticks - 5, 999'999, 0);
            Event b2 = bk(T + 1, Side::Bid, ev[cut > 0 ? cut - 1 : 0].price_ticks + 5, 888'888, kBatchLast);
            p.push_back(b1);
            p.push_back(b2);
            p.push_back(tr(T + 1, Aggressor::Buy, b1.price_ticks, 777'777));
            if (mode == 0) {
                // delete everything after T (apart from the injected rows)
            } else if (mode == 1) {
                // keep the future but scramble sizes/prices/sides
                for (std::size_t i = cut; i < ev.size(); ++i) {
                    Event e = ev[i];
                    e.qty_lots = static_cast<Qty>(rng.below(1000));
                    e.price_ticks += static_cast<Px>(rng.range(-50, 50));
                    if (rng.chance(0.3)) e.side ^= 1;
                    p.push_back(e);
                }
            } else if (mode == 2) {
                // inject a mid-day snapshot right after T, then the original future
                p.push_back(bk(T + 2, Side::Bid, 10, 1, kSnapshot));
                p.push_back(bk(T + 2, Side::Ask, 5'000'000, 1, kSnapshot | kBatchLast));
                for (std::size_t i = cut; i < ev.size(); ++i) p.push_back(ev[i]);
            } else {
                // drop a random half of the future
                for (std::size_t i = cut; i < ev.size(); ++i)
                    if (rng.chance(0.5)) p.push_back(ev[i]);
            }
            const std::vector<double> pert = compute_features(p);
            REQUIRE(pert.size() / kNumCols >= keep);
            CHECK(same_bits(base.data(), pert.data(), keep * kNumCols));
            checked_rows += static_cast<int>(keep);
        }
    }
    CHECK(checked_rows > 10'000);
}

TEST_CASE("features: an event at exactly T is included in row T (and changes it)") {
    std::vector<Event> ev;
    snapshot(ev, kDay, 100, 101, {10}, {10});
    ev.push_back(bk(kDay + 50 * kMs, Side::Bid, 100, 12));
    ev.push_back(bk(kDay + 200 * kMs, Side::Bid, 99, 3));
    const Rows a = run(ev);
    std::vector<Event> ev2 = ev;
    ev2.insert(ev2.begin() + 3, tr(kDay + 100 * kMs, Aggressor::Sell, 100, 2));  // trade at exactly T
    ev2.insert(ev2.begin() + 3, bk(kDay + 100 * kMs, Side::Ask, 101, 40));       // book row at exactly T
    const Rows b = run(ev2);
    const Ts T = kDay + 100 * kMs;
    CHECK(a.get(T, kColTradeCount1s) == 0.0);
    CHECK(b.get(T, kColTradeCount1s) == 1.0);
    CHECK(b.get(T, kColObi1) == doctest::Approx((12.0 - 40.0) / 52.0));
    CHECK(a.get(T, kColObi1) == doctest::Approx((12.0 - 10.0) / 22.0));
    // the earlier row is unaffected
    CHECK(same_bits(a.d.data(), b.d.data(), static_cast<std::size_t>(a.find(T)) * kNumCols));
}

TEST_CASE("npy header is valid v1.0 and 64-byte aligned") {
    const std::string h = npy_header_f8(864000, 25);
    CHECK(h.size() % 64 == 0);
    CHECK(h.substr(0, 6) == "\x93NUMPY");
    CHECK(h[6] == 1);
    CHECK(h[7] == 0);
    const std::size_t hl = static_cast<unsigned char>(h[8]) | (static_cast<std::size_t>(static_cast<unsigned char>(h[9])) << 8);
    CHECK(hl + 10 == h.size());
    CHECK(h.back() == '\n');
    CHECK(h.find("'shape': (864000, 25)") != std::string::npos);
    CHECK(h.find("'descr': '<f8'") != std::string::npos);
    CHECK(h.find("'fortran_order': False") != std::string::npos);
}
