// Execution mode (SPEC §5.1): parent orders with a deadline.
#include <cmath>
#include <cstring>
#include <string>
#include <vector>

#include <doctest/doctest.h>

#include "mmsim/event_reader.hpp"
#include "mmsim/parent_exec.hpp"
#include "mmsim/synth.hpp"

using namespace mmsim;

namespace {

constexpr Ts kT0 = 600'000'000;      // the first parent arrives here + model latency
constexpr Ts kLag = 1000;            // local - exchange time of every test event
constexpr Ts kModel = 1000;

// One quiet market: bid 10000 x 10, ask 10002 x 3, 10003 x 50, and a deep row every 10 ms.
struct Market {
    std::vector<Event> ev;
    void book(Side s, Px px, Qty q, Ts exch, Ts local = 0) { push(EventType::Book, static_cast<int>(s), px, q, exch, local); }
    void trade(Aggressor a, Px px, Qty q, Ts exch, Ts local = 0) { push(EventType::Trade, static_cast<int>(a), px, q, exch, local); }
    void push(EventType t, int side, Px px, Qty q, Ts exch, Ts local) {
        Event e{};
        e.local_ts_us = local ? local : exch + kLag;
        e.exch_ts_us = exch;
        e.qty_lots = q;
        e.price_ticks = px;
        e.type = static_cast<std::uint8_t>(t);
        e.side = static_cast<std::uint8_t>(side);
        e.flags = kBatchLast;
        ev.push_back(e);
    }
    explicit Market(Ts seconds = 20) {
        const Ts t = kT0 - 1'000'000;
        book(Side::Bid, 10000, 10, t);
        book(Side::Bid, 9999, 50, t);
        book(Side::Ask, 10002, 3, t);
        book(Side::Ask, 10003, 50, t);
        for (Ts k = 1; k < (seconds + 1) * 100; ++k) book(Side::Bid, 9000, 1 + k % 2, t + k * 10'000);
    }
    std::vector<Event> sorted() const {
        auto v = ev;
        std::stable_sort(v.begin(), v.end(), [](const Event& a, const Event& b) { return a.local_ts_us < b.local_ts_us; });
        return v;
    }
};

ParentConfig config() {
    ParentConfig c;
    c.exec.seed = 7;
    c.exec.latency.model_us = kModel;
    c.exec.engine.window_ticks = 1 << 14;
    c.exec.engine.max_orders = 1 << 14;
    c.exec.engine.far_reserve = 64;
    c.warmup_us = 0;
    c.deadline_us = 2'000'000;
    c.interval_us = 1'000'000'000;  // one parent
    c.notional = 5000.2;            // 5 lots at mid 10001 x 0.1 (lot 1)
    c.alternate = true;             // the first one buys
    return c;
}

struct Run {
    ParentResult R;
    std::vector<ParentRow> rows;
};
Run run(const ParentConfig& c, const std::vector<Event>& ev, SigStream* sig = nullptr) {
    Run r;
    DayScanner d;
    d.add(ev);
    const DayScan scan = d.finish();
    SpanSource src(ev);
    r.R = run_parents(c, make_evt_header(20250101, "TEST", 0.1, 1.0, ev.size()), src, scan, sig, r.rows);
    CHECK(r.R.ledger_ok);
    CHECK(r.R.engine_ok);
    CHECK(r.R.events == ev.size());
    return r;
}

double bps(double px, double mid = 10001) { return (px - mid) / mid * 1e4; }

// value(k) on the 100 ms grid, from 1 s before the parent.
template <class F>
void load_sig(SigStream& s, Ts latency, F value) {
    constexpr std::uint64_t n = 100;
    std::vector<std::byte> b(kSigV1HeaderBytes + n * kSigRecordBytes);
    const std::uint32_t ver = 1;
    std::memcpy(b.data(), kSigMagic, 8);
    std::memcpy(b.data() + 8, &ver, 4);
    for (std::uint64_t i = 0; i < n; ++i) {
        const Ts ts = kT0 - 1'000'000 + static_cast<Ts>(i) * 100'000;
        const float v = value(ts);
        std::memcpy(b.data() + kSigV1HeaderBytes + i * 16, &ts, 8);
        std::memcpy(b.data() + kSigV1HeaderBytes + i * 16 + 8, &v, 4);
    }
    REQUIRE(s.load(b, latency));
}

}  // namespace

TEST_CASE("parents: crossing walks the book and pays the taker fee") {
    ParentConfig c = config();
    c.policy.cross_at_once = true;
    const Run r = run(c, Market().sorted());
    REQUIRE(r.rows.size() == 1);
    const ParentRow& p = r.rows[0];
    CHECK(p.side == Side::Bid);
    CHECK(p.arrival_ts == kT0 + kModel);
    CHECK(p.mid == 10001);
    CHECK(p.qty == 5);
    CHECK(p.taker_qty == 5);
    CHECK(p.maker_qty == 0);
    CHECK(p.avg_px() == doctest::Approx((3 * 10002 + 2 * 10003) / 5.0));
    CHECK(p.fees == doctest::Approx(p.avg_px() * 0.1 * 5 * 5e-4));
    CHECK(p.cost_bps == doctest::Approx(bps(p.avg_px()) + 5 * p.avg_px() / 10001));
    CHECK(p.done_ts == p.arrival_ts + 5000);
    CHECK(p.in_time);
}

TEST_CASE("parents: the crossing uses the book at its arrival, or the next one") {
    ParentConfig c = config();
    c.policy.cross_at_once = true;
    Market m;
    const Ts arrive = kT0 + kModel + 5000;
    m.book(Side::Ask, 10002, 0, arrive - 10);  // before the arrival: always seen
    m.book(Side::Ask, 10003, 0, arrive + 10);
    m.book(Side::Ask, 10004, 9, arrive + 10);
    CHECK(run(c, m.sorted()).rows[0].avg_px() == 10003);
    c.cross_book = CrossBook::After;
    CHECK(run(c, m.sorted()).rows[0].avg_px() == 10004);
}

TEST_CASE("parents: a resting order fills as maker after the queue ahead") {
    Market m;
    m.trade(Aggressor::Sell, 10000, 12, kT0 + 500'000);  // 10 ahead of us, then 2 of our 5
    m.trade(Aggressor::Sell, 10000, 3, kT0 + 700'000);
    const Run r = run(config(), m.sorted());
    const ParentRow& p = r.rows[0];
    CHECK(p.maker_qty == 5);
    CHECK(p.taker_qty == 0);
    CHECK(p.avg_px() == 10000);
    CHECK(p.cost_bps == doctest::Approx(bps(10000) + 2 * 10000 / 10001.0));
    CHECK(p.done_ts == kT0 + 700'000);
    CHECK(p.reason == CrossReason::None);
    CHECK(r.R.st.fill_qty == 5);
}

TEST_CASE("parents: late fills of a cancelled order reduce the crossing, never double it") {
    const ParentConfig c = config();
    const Ts arrival = kT0 + kModel, deadline = arrival + c.deadline_us;
    const Ts decided = deadline - 100'000;  // the last decision that leaves time for the round trip
    const Ts cancel_at = decided + 5000;
    const Ts cross_at = cancel_at + 5000 + 5000;
    for (const Qty late : {0, 2, 5}) {  // our lots filled between the decision and the cancel
        CAPTURE(late);
        Market m;
        // The print reaches us long after the market order has arrived at the exchange.
        if (late) m.trade(Aggressor::Sell, 10000, 10 + late, cancel_at - 100, cross_at + 20'000);
        m.trade(Aggressor::Sell, 10000, 50, cancel_at, cross_at + 21'000);  // after the cancel: not ours
        const Run r = run(c, m.sorted());
        const ParentRow& p = r.rows[0];
        CHECK(p.cross_decided_ts == decided);
        CHECK(p.reason == CrossReason::Deadline);
        CHECK(p.maker_qty == late);
        CHECK(p.taker_qty == 5 - late);
        CHECK(p.complete);
        CHECK(p.in_time);
        CHECK(p.done_ts == (late == 5 ? cancel_at - 100 : cross_at));
        CHECK(p.cash == late * 10000 + std::min<Qty>(3, 5 - late) * 10002 + std::max<Qty>(0, 2 - late) * 10003);
    }
}

TEST_CASE("parents: moving the order submits only what is left") {
    ParentConfig c = config();
    Market m;
    m.trade(Aggressor::Sell, 10000, 12, kT0 + 300'000);   // 2 of 5
    m.book(Side::Bid, 10001, 4, kT0 + 450'000);           // the touch moves away
    m.trade(Aggressor::Sell, 10001, 40, kT0 + 900'000);   // fills the rest at the new price
    Run r = run(c, m.sorted());
    CHECK(r.rows[0].orders == 2);
    CHECK(r.rows[0].cancels == 1);
    CHECK(r.rows[0].maker_qty == 5);
    CHECK(r.rows[0].cash == 2 * 10000 + 3 * 10001);
    c.policy.repeg_bps = 1.5;  // one tick is 1 bp: stay; the print then goes through our price
    r = run(c, m.sorted());
    CHECK(r.rows[0].orders == 1);
    CHECK(r.rows[0].maker_qty == 2);
    CHECK(r.rows[0].taker_qty == 3);
}

TEST_CASE("parents: give-up time, stop and imbalance rules") {
    ParentConfig c = config();
    c.policy.give_up_us = 700'000;
    CHECK(run(c, Market().sorted()).rows[0].reason == CrossReason::GiveUp);
    CHECK(run(c, Market().sorted()).rows[0].cross_decided_ts == kT0 + kModel + 700'000);
    c.policy = {};
    c.policy.stop_bps = 1.9;  // the mid moves 2 ticks = 2.0 bp at +420 ms
    Market m;
    for (const Px px : {10002, 10003}) m.book(Side::Ask, px, 0, kT0 + 420'000);
    m.book(Side::Ask, 10006, 60, kT0 + 420'000);
    CHECK(run(c, m.sorted()).rows[0].reason == CrossReason::Stop);
    CHECK(run(c, m.sorted()).rows[0].cross_decided_ts == kT0 + kModel + 500'000);
    // bid 10, ask 3: imbalance 7/13 = 0.538 says up, against a buyer
    c.policy = {};
    c.policy.signal = ParentSignal::Imbalance;
    c.policy.cross_at = 0.53;
    CHECK(run(c, Market().sorted()).rows[0].reason == CrossReason::Signal);
    c.policy.cross_at = 0.55;
    CHECK(run(c, Market().sorted()).rows[0].reason == CrossReason::Deadline);
    // ask 30: imbalance -0.5 says down, so a buyer stays out until the deadline
    c.policy.cross_at = 0;
    c.policy.wait_at = 0.49;
    Market d;
    d.book(Side::Ask, 10002, 30, kT0 - 500'000);
    CHECK(run(c, d.sorted()).rows[0].orders == 0);
    CHECK(run(c, d.sorted()).rows[0].taker_qty == 5);
}

// The forecast turns at feature time S. It may not act before S + model latency, whatever the
// latency, so the first decision that can use it is the grid time S + latency. Using the value
// at S, or the record of the next step, moves cross_decided_ts and fails here.
TEST_CASE("parents: a forecast is never used before it is visible") {
    for (const Ts lat : {Ts{0}, Ts{1000}, Ts{30'000}, Ts{100'000}, Ts{250'000}}) {
        CAPTURE(lat);
        ParentConfig c = config();
        c.exec.latency.model_us = lat;
        c.policy.signal = ParentSignal::Forecast;
        c.policy.cross_at = 1e-4;
        const Ts S = kT0 + 600'000;
        SigStream s;
        load_sig(s, lat, [&](Ts ts) { return ts >= S ? 1e-3f : 0.0f; });
        const Run r = run(c, Market().sorted(), &s);
        const ParentRow& p = r.rows[0];
        CHECK(r.R.signal_ok);
        CHECK(p.reason == CrossReason::Signal);
        CHECK(p.cross_decided_ts == S + lat);
        CHECK(p.cross_signal_ts == S);
    }
    // A stream that shows its values too early is reported.
    ParentConfig c = config();
    c.policy.signal = ParentSignal::Forecast;
    c.policy.cross_at = 1e-4;
    c.exec.latency.model_us = 50'000;
    SigStream s;
    load_sig(s, 0, [](Ts) { return 0.0f; });
    const auto ev = Market().sorted();
    DayScanner d;
    d.add(ev);
    const DayScan scan = d.finish();
    SpanSource src(ev);
    std::vector<ParentRow> rows;
    c.step_us = 20'000;  // 50 ms grid offset: values up to 10 ms old would count as fresh
    const ParentResult R = run_parents(c, make_evt_header(20250101, "TEST", 0.1, 1.0, ev.size()), src, scan, &s, rows);
    CHECK_FALSE(R.signal_ok);
}

TEST_CASE("parents: nothing trades inside a reconnect gap") {
    ParentConfig c = config();
    c.policy.cross_at_once = true;
    Market m;
    const Ts arrive = kT0 + kModel + 5000;
    std::erase_if(m.ev, [&](const Event& e) { return e.exch_ts_us > kT0 + 2000 && e.exch_ts_us < kT0 + 600'000; });
    for (const auto& [s, px] : {std::pair{Side::Bid, 10010}, std::pair{Side::Ask, 10012}}) {
        m.book(s, px, 20, kT0 + 595'000);
        m.ev.back().flags |= kSnapshot;
    }
    const Run r = run(c, m.sorted());
    const ParentRow& p = r.rows[0];
    CHECK(r.R.st.gaps == 1);
    CHECK(p.gap);
    CHECK(p.avg_px() == 10012);
    CHECK(p.done_ts > arrive + 500'000);
}

TEST_CASE("parents: every policy conserves quantity and cash on a random market") {
    SynthConfig sc;
    sc.n_events = 60'000;
    sc.start_ts_us = kT0 - 1'000'000;
    auto ev = make_synthetic_events(sc);
    const Ts t0 = ev.front().local_ts_us;
    const Ts stretch = std::max<Ts>(1, 300'000'000 / (ev.back().local_ts_us - t0));
    for (Event& e : ev) {
        const Ts lag = e.local_ts_us - e.exch_ts_us;
        e.local_ts_us = t0 + (e.local_ts_us - t0) * stretch;
        e.exch_ts_us = e.local_ts_us - lag;
    }
    std::vector<ParentRow> first;
    Qty maker = 0, taker = 0;
    for (const CancelModel cm : {CancelModel::Uniform, CancelModel::Front, CancelModel::Back})
        for (int k = 0; k < 6; ++k) {
            CAPTURE(k);
            ParentConfig c = config();
            c.exec.cancel_model = cm;
            c.exec.latency.entry_us = c.exec.latency.cancel_us = c.ack_us = k % 2 ? 100'000 : 5000;
            c.interval_us = 3'000'000;
            c.notional = 20'000;
            c.alternate = false;
            c.policy.cross_at_once = k == 5;
            c.policy.repeg_bps = k == 1 ? 1e9 : 0;
            c.policy.give_up_us = k == 2 ? 600'000 : 0;
            c.policy.stop_bps = k == 3 ? 1 : 0;
            if (k >= 3) c.policy.signal = ParentSignal::Imbalance, c.policy.cross_at = 0.8, c.policy.wait_at = 0.3;
            const Run r = run(c, ev);
            REQUIRE(r.rows.size() > 50);
            CHECK(r.R.double_executions == 0);
            for (const ParentRow& p : r.rows) {
                if (!p.complete) continue;
                CHECK(p.maker_qty + p.taker_qty == p.qty);
                CHECK(std::isfinite(p.cost_bps));
                CHECK((p.in_time || p.gap));
                maker += p.maker_qty;
                taker += p.taker_qty;
            }
            if (first.empty()) first = r.rows;  // paired: same parents whatever the policy
            for (std::size_t i = 0; i < first.size(); ++i) {
                CHECK(r.rows[i].arrival_ts == first[i].arrival_ts);
                CHECK(r.rows[i].side == first[i].side);
                CHECK(r.rows[i].mid == first[i].mid);
                CHECK(r.rows[i].qty == first[i].qty);
            }
        }
    CHECK(maker > 0);
    CHECK(taker > 0);
}
