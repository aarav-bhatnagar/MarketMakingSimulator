#include <algorithm>
#include <cstring>
#include <span>
#include <vector>

#include <doctest/doctest.h>

#include "mmsim/backtest.hpp"
#include "mmsim/evt_slice.hpp"
#include "mmsim/fill_match.hpp"
#include "mmsim/event_reader.hpp"
#include "mmsim/synth.hpp"

using namespace mmsim;

namespace {

constexpr std::uint32_t kDate = 20241201;

DayConfig day_cfg() {
    DayConfig c;
    c.warmup_us = kMinuteUs;
    c.as.order_notional = 100.0;
    c.exec.fees.maker_bps = 1.0;
    return c;
}

std::vector<Event> synth_events() {
    SynthConfig s;
    s.n_events = 300'000;
    s.p_jump = 0;
    return make_synthetic_events(s);
}

// .sig v1 image: value(ts) every 100 ms over [t0, t1].
template <class Fn>
SigStream make_sig(Ts t0, Ts t1, Fn&& value, Ts latency = 1000) {
    std::vector<std::byte> b(kSigV1HeaderBytes);
    std::memcpy(b.data(), kSigMagic, 8);
    const std::uint32_t h[2] = {1, kDate};
    std::memcpy(b.data() + 8, h, 8);
    std::memcpy(b.data() + 16, "TEST", 4);
    for (Ts t = (t0 / 100'000 + 1) * 100'000; t <= t1; t += 100'000) {
        std::byte r[kSigRecordBytes] = {};
        const float v = value(t);
        std::memcpy(r, &t, 8);
        std::memcpy(r + 8, &v, 4);
        b.insert(b.end(), r, r + kSigRecordBytes);
    }
    SigStream s;
    REQUIRE(s.load(b, latency, kDate, "TEST"));
    return s;
}

// .sig v3 image with one distance node: net(ts, side) at every distance.
template <class Fn>
SigStream make_fill_sig(Ts t0, Ts t1, Fn&& net, Ts latency = 1000) {
    std::vector<std::byte> b(kSigV2HeaderBytes + 4);
    std::memcpy(b.data(), kSigMagic, 8);
    const std::uint32_t h[2] = {3, kDate}, one = 1;
    std::memcpy(b.data() + 8, h, 8);
    std::memcpy(b.data() + 16, "TEST", 4);
    std::memcpy(b.data() + 120, &one, 4);
    std::uint64_t n = 0;
    for (Ts t = (t0 / 100'000 + 1) * 100'000; t <= t1; t += 100'000, ++n) {
        std::byte r[24] = {};
        const float v[4] = {1000.0f, 0.0f, net(t, 0), net(t, 1)};
        std::memcpy(r, &t, 8);
        std::memcpy(r + 8, v, 16);
        b.insert(b.end(), r, r + 24);
    }
    std::memcpy(b.data() + 48, &n, 8);
    SigStream s;
    REQUIRE(s.load(b, latency, kDate, "TEST"));
    return s;
}

bool same_fills(const std::vector<FillRow>& a, const std::vector<FillRow>& b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i)
        if (a[i].local_ts != b[i].local_ts || a[i].px != b[i].px || a[i].qty != b[i].qty || a[i].side != b[i].side ||
            a[i].fee != b[i].fee)
            return false;
    return true;
}

}  // namespace

TEST_CASE("backtest: deterministic, checks pass, trace does not change the run") {
    const auto ev = synth_events();
    const EvtHeader h = make_evt_header(kDate, "TEST", 0.1, 0.001, ev.size());
    std::vector<GapRange> gaps;
    find_reconnect_gaps(ev, gaps);
    std::vector<FillRow> f1, f2;
    std::vector<TraceRow> tr;
    const DayConfig c = day_cfg();
    const DayResult a = run_day(c, h, ev, gaps, 0.0, false, nullptr, f1);
    const DayResult b = run_day(c, h, ev, gaps, 0.0, false, nullptr, f2, &tr);
    REQUIRE(a.started);
    CHECK(a.maker_fills > 0);
    CHECK((a.ledger_ok && a.engine_ok && a.qmax_ok));
    CHECK(a.pf.position() == 0);
    CHECK(a.eq_final == b.eq_final);
    CHECK(same_fills(f1, f2));
    REQUIRE(!tr.empty());
    CHECK(tr.front().ts == a.start_ts);
    CHECK(tr.front().equity == 0.0);
    for (std::size_t i = 1; i < tr.size(); ++i) REQUIRE(tr[i].ts == tr[i - 1].ts + c.step_us);
    for (const TraceRow& t : tr)
        if (t.bid != kNoBid && t.ask != kNoAsk) REQUIRE(t.bid < t.ask);
}

TEST_CASE("backtest: signal use (alpha = 0, stale, no lookahead)") {
    const auto ev = synth_events();
    const EvtHeader h = make_evt_header(kDate, "TEST", 0.1, 0.001, ev.size());
    std::vector<GapRange> gaps;
    find_reconnect_gaps(ev, gaps);
    const Ts t0 = ev.front().local_ts_us, t1 = ev.back().local_ts_us;
    DayConfig c = day_cfg();
    std::vector<FillRow> plain, f;
    const DayResult base = run_day(c, h, ev, gaps, 0.0, false, nullptr, plain);
    CHECK(base.signal_decisions == 0);

    const auto wave = [](Ts t) { return (t / 1'000'000) % 2 ? 5e-6f : -5e-6f; };
    SigStream s = make_sig(t0, t1, wave);
    run_day(c, h, ev, gaps, 0.0, false, &s, f);
    CHECK(same_fills(plain, f));  // alpha = 0 nests AS exactly

    c.as.alpha = 1.0;
    std::vector<TraceRow> tr_full, tr_cut;
    const DayResult on = run_day(c, h, ev, gaps, 0.0, false, &s, f, &tr_full);
    CHECK(on.signal_decisions > 0);
    CHECK_FALSE(same_fills(plain, f));

    // Values that stop before quoting starts are stale: plain AS.
    SigStream old = make_sig(t0, base.start_ts - 1'000'000, wave);
    const DayResult st = run_day(c, h, ev, gaps, 0.0, false, &old, f);
    CHECK(st.signal_decisions == 0);
    CHECK(same_fills(plain, f));

    // A record stamped T is visible from T + 1 ms, so changing values from `cut` on leaves
    // every decision up to and including `cut` unchanged.
    const Ts cut = (base.start_ts + t1) / 2 / 100'000 * 100'000;
    SigStream alt = make_sig(t0, t1, [&](Ts t) { return t >= cut ? 5e-5f : wave(t); });
    run_day(c, h, ev, gaps, 0.0, false, &alt, f, &tr_cut);
    REQUIRE(tr_cut.size() == tr_full.size());
    bool later_differs = false;
    for (std::size_t i = 0; i < tr_full.size(); ++i) {
        const bool same = tr_full[i].bid == tr_cut[i].bid && tr_full[i].ask == tr_cut[i].ask &&
                          tr_full[i].equity == tr_cut[i].equity;
        if (tr_full[i].ts <= cut) REQUIRE(same);
        else later_differs |= !same;
    }
    CHECK(later_differs);
}

TEST_CASE("backtest: empty input and corrupt slices are refused") {
    std::vector<FillRow> f;
    CHECK_FALSE(run_day(DayConfig{}, EvtHeader{}, {}, {}, 0.0, false, nullptr, f).started);

    EvtHeader h = make_evt_header(kDate, "TEST", 0.1, 0.001, 1);
    const std::uint32_t len[5] = {1, 1, 1, 1, 1};
    std::vector<std::uint8_t> b(kSliceMagic, kSliceMagic + 8);
    const auto add = [&](const void* p, std::size_t n) {
        const auto* q = static_cast<const std::uint8_t*>(p);
        b.insert(b.end(), q, q + n);
    };
    add(&h, sizeof h);
    add(len, sizeof len);
    for (const int v : {20, 4, 6, 3, 0b1011}) b.push_back(static_cast<std::uint8_t>(v));  // zigzag 10, 2, 3, -2; bits
    EvtHeader out{};
    std::vector<Event> ev;
    REQUIRE(decode_slice(b, out, ev).empty());
    REQUIRE(ev.size() == 1);
    CHECK(ev[0].local_ts_us == 10);
    CHECK(ev[0].exch_ts_us == 8);
    CHECK(ev[0].qty_lots == 3);
    CHECK(ev[0].price_ticks == -2);
    CHECK(ev[0].type == 1);
    CHECK(ev[0].side == 1);
    CHECK(ev[0].flags == 2);
    auto bad = b;
    bad[bad.size() - 2] = 0x80;  // unterminated varint
    CHECK_FALSE(decode_slice(bad, out, ev).empty());
    bad = b;
    bad.pop_back();
    CHECK_FALSE(decode_slice(bad, out, ev).empty());
    CHECK_FALSE(decode_slice({}, out, ev).empty());
}

namespace {

// The synthetic day with its time axis stretched (feed lags kept), long enough for several
// scoring minutes; no reconnect snapshots.
std::vector<Event> long_day(int stretch = 6) {
    SynthConfig s;
    s.n_events = 300'000;
    s.p_jump = 0;
    s.p_reconnect = 0;
    auto ev = make_synthetic_events(s);
    const Ts t0 = ev.front().local_ts_us;
    for (Event& e : ev) {
        const Ts lag = e.local_ts_us - e.exch_ts_us;
        e.local_ts_us = t0 + (e.local_ts_us - t0) * stretch;
        e.exch_ts_us = e.local_ts_us - lag;
    }
    return ev;
}

DayResult run(const DayConfig& c, const std::vector<Event>& ev, std::vector<FillRow>& f,
              std::vector<TraceRow>* tr = nullptr, std::span<const GapRange> gaps = {}) {
    const EvtHeader h = make_evt_header(kDate, "TEST", 0.1, 0.001, ev.size());
    return run_day(c, h, ev, gaps, 0.0, false, nullptr, f, tr);
}

// Inventory PnL rebuilt from the output rows only (tick 0.1, lot 0.001): the position held
// times each change of the mid, over the grid rows and fills in time order.
double inventory_from_rows(const std::vector<TraceRow>& tr, const std::vector<FillRow>& f) {
    double pnl = 0, mark = tr.front().mid;
    Qty pos = 0;
    const auto move_to = [&](double m) {
        pnl += static_cast<double>(pos) * (m - mark) * 0.1 * 0.001;
        mark = m;
    };
    std::size_t k = 0;
    const auto fill = [&] {
        move_to(f[k].mid);
        pos = f[k++].pos_after;
    };
    for (const TraceRow& t : tr) {
        while (k < f.size() && f[k].local_ts <= t.ts) fill();
        move_to(t.mid);
    }
    while (k < f.size()) fill();
    return pnl;
}

void cut_after(std::vector<Event>& ev, Ts t) {
    std::erase_if(ev, [t](const Event& e) { return e.local_ts_us > t; });
}

}  // namespace

TEST_CASE("backtest: changing future events does not change earlier decisions") {
    const auto ev = long_day();
    std::vector<FillRow> f1, f2;
    std::vector<TraceRow> t1, t2;
    const DayConfig c = day_cfg();
    const DayResult a = run(c, ev, f1, &t1);
    REQUIRE(a.started);
    const Ts cut = (a.start_ts + a.end_ts) / 2 / c.step_us * c.step_us;
    auto alt = ev;  // same timestamps, different book sizes and trade prints after `cut`
    for (Event& e : alt)
        if (e.local_ts_us > cut) e.qty_lots = e.qty_lots * 3 + (e.is_trade() ? 200 : 0);
    run(c, alt, f2, &t2);
    REQUIRE(t1.size() == t2.size());
    bool later_differs = false;
    for (std::size_t i = 0; i < t1.size(); ++i) {
        const bool same = t1[i].bid == t2[i].bid && t1[i].ask == t2[i].ask && t1[i].mid == t2[i].mid &&
                          t1[i].equity == t2[i].equity && t1[i].position == t2[i].position;
        if (t1[i].ts <= cut) REQUIRE(same);
        else later_differs |= !same;
    }
    CHECK(later_differs);
    const auto upto = [&](std::vector<FillRow> f) {
        std::erase_if(f, [&](const FillRow& x) { return x.local_ts > cut; });
        return f;
    };
    CHECK(!upto(f1).empty());
    CHECK(same_fills(upto(f1), upto(f2)));
}

TEST_CASE("backtest: warm-up, minute series and end-of-day booking") {
    auto ev = long_day();
    DayConfig c = day_cfg();
    std::vector<FillRow> f;
    std::vector<TraceRow> tr;
    std::span<const GapRange> gaps;
    const Ts start = ev.front().local_ts_us + kMinuteUs;  // the first event is on a whole minute
    const auto check_day = [&](const DayResult& r) {
        REQUIRE(r.started);
        const auto& s = r.pf.series();
        REQUIRE(s.size() >= 3);
        CHECK(s.front().ts == r.start_ts);
        CHECK(s.front().equity == 0.0);
        for (const FillRow& x : f) REQUIRE(x.local_ts > r.start_ts);  // nothing trades in the warm-up
        for (std::size_t i = 1; i + 1 < s.size(); ++i) {
            REQUIRE(s[i].ts % kMinuteUs == 0);
            if (i > 1) REQUIRE(s[i].ts - s[i - 1].ts == kMinuteUs);
        }
        // the exit is booked in the last sample, inside a return of at least 59 s
        const Ts last = s.back().ts - s[s.size() - 2].ts;
        CHECK(last >= kMinuteUs - 1'000'000);
        CHECK(last < 2 * kMinuteUs);
        CHECK(s.back().ts == r.end_ts);
        CHECK(s.back().equity == r.eq_final);
        CHECK(s.back().position == 0);
        CHECK(r.eq_final == doctest::Approx(r.eq_pre_eod - r.liq_cost - r.liq_fees).epsilon(1e-9));
        // independent inventory PnL closes the decomposition
        CHECK(r.decomp_ok);
        CHECK(r.inventory_pnl != 0.0);
        CHECK(r.inventory_pnl == doctest::Approx(inventory_from_rows(tr, f)).epsilon(1e-9));
        // ... and is not derived from the equity change: with a fault in the final equity it
        // stays the same and the check fails. A residual would absorb the fault.
        DayConfig bad = c;
        bad.test_equity_fault = 0.01;
        std::vector<FillRow> fb;
        const DayResult b = run(bad, ev, fb, nullptr, gaps);
        CHECK(b.inventory_pnl == r.inventory_pnl);
        CHECK_FALSE(b.decomp_ok);
        CHECK(b.decomp_error == doctest::Approx(-0.01).epsilon(1e-6));
        CHECK((r.ledger_ok && r.engine_ok && r.qmax_ok));
    };
    cut_after(ev, start + 4 * kMinuteUs - 1000);  // full last minute (minus a sliver)
    DayResult r = run(c, ev, f, &tr);
    check_day(r);
    CHECK(r.start_ts == start);
    CHECK(r.pf.series().size() == 5);
    const bool exit_seen = r.pos_pre_eod != 0;

    cut_after(ev, start + 3 * kMinuteUs + 300'000);  // 0.3 s past a minute: merged
    r = run(c, ev, f, &tr);
    check_day(r);
    CHECK(r.pf.series().size() == 4);
    CHECK((exit_seen || r.pos_pre_eod != 0));

    // Invalid book (a gap) at the warm-up end: a late start, then whole minutes again.
    const GapRange g{start - 50'000, start + 7'250'000};
    gaps = {&g, 1};
    r = run(c, ev, f, &tr, gaps);
    check_day(r);
    CHECK(r.start_ts == start + 7'300'000);
    CHECK(r.pf.series()[1].ts == start + kMinuteUs);
}

TEST_CASE("backtest: |q| <= q_max with cancels in flight") {
    const auto ev = long_day();
    DayConfig c = day_cfg();
    c.as.q_max_units = 2.0;
    c.as.k_min = 5.0;                // quote at the touch
    c.as.max_quote_age_us = 100'000; // replace on every decision
    c.exec.latency.entry_us = c.exec.latency.cancel_us = 250'000;
    std::vector<FillRow> f;
    const DayResult r = run(c, ev, f);
    REQUIRE(r.started);
    CHECK(r.guard_blocks > 0);  // working orders plus cancels in flight did bind
    Qty pos = 0, mx = 0;
    for (const FillRow& x : f) {
        pos += x.side == Side::Bid ? x.qty : -x.qty;
        CHECK(pos == x.pos_after);
        mx = std::max(mx, pos < 0 ? -pos : pos);
    }
    CHECK(mx > 0);
    CHECK(mx <= r.q_max);
    CHECK(mx == r.pf.max_abs_position());
    CHECK((r.qmax_ok && r.decomp_ok));
}

TEST_CASE("backtest: both cancels leave before any submit") {
    // Every order is replaced at every 100 ms decision: entry 50 ms, cancel 1 ms. An order
    // decided at T can fill only for exchange times in [T + 50 ms, T + 101 ms). If the bid's
    // submit went out first, the shared FIFO would hold the ask's cancel until T + 150 ms.
    const auto ev = long_day();
    DayConfig c = day_cfg();
    c.as.k_min = 5.0;
    c.as.max_quote_age_us = 100'000;
    c.exec.latency.entry_us = 50'000;
    c.exec.latency.cancel_us = 1'000;
    std::vector<FillRow> f;
    const DayResult r = run(c, ev, f);
    REQUIRE(r.started);
    int n[2] = {0, 0};
    for (const FillRow& x : f) {
        if (x.src == FillSource::Liquidation) continue;
        ++n[x.side == Side::Bid ? 0 : 1];
        const Ts phase = x.exch_ts % 100'000;
        CHECK((phase >= 50'000 || phase < 1'000));
    }
    CHECK(n[0] > 10);
    CHECK(n[1] > 10);
}

TEST_CASE("backtest: a stale signal counts as 0, and the model latency is applied once") {
    const auto ev = long_day();
    const EvtHeader h = make_evt_header(kDate, "TEST", 0.1, 0.001, ev.size());
    const Ts t0 = ev.front().local_ts_us, t1 = ev.back().local_ts_us;
    DayConfig c = day_cfg();
    c.as.alpha = 1.0;
    std::vector<FillRow> f;
    std::vector<TraceRow> plain, tr;
    const DayResult base = run_day(c, h, ev, {}, 0.0, false, nullptr, f, &plain);
    const Ts mid = (base.start_ts + t1) / 2 / 100'000 * 100'000;

    // Constant signal up to and including `mid`, at latency 1 ms: the record stamped T is
    // used at T + 100 ms only, so the last decision with a signal is at mid + 100 ms.
    SigStream s = make_sig(t0, mid, [](Ts) { return 2e-5f; });
    DayResult r = run_day(c, h, ev, {}, 0.0, false, &s, f, &tr);
    CHECK(r.signal_decisions == static_cast<std::uint64_t>((mid + 100'000 - base.start_ts) / 100'000 + 1));

    // A zero signal after `mid` quotes exactly like no record at all.
    SigStream z = make_sig(t0, t1, [&](Ts t) { return t <= mid ? 2e-5f : 0.0f; });
    std::vector<FillRow> fz;
    std::vector<TraceRow> tz;
    run_day(c, h, ev, {}, 0.0, false, &z, fz, &tz);
    CHECK(same_fills(f, fz));
    CHECK(tr.back().equity == tz.back().equity);
    CHECK(tr.back().equity != plain.back().equity);
}

TEST_CASE("backtest: model latencies from 1 us to 100 ms are the same run") {
    // Records and decisions share the 100 ms grid, so a record stamped T is first used at
    // T + 100 ms for every latency in (0, 100 ms] (SPEC §6).
    const auto ev = long_day();
    const EvtHeader h = make_evt_header(kDate, "TEST", 0.1, 0.001, ev.size());
    const Ts t0 = ev.front().local_ts_us, t1 = ev.back().local_ts_us;
    const auto wave = [](Ts t) { return static_cast<float>((t / 100'000) % 7 - 3) * 1e-5f; };
    DayConfig c = day_cfg();
    c.as.alpha = 1.0;
    const auto go = [&](Ts latency) {
        SigStream s = make_sig(t0, t1, wave, latency);
        std::vector<FillRow> f;
        run_day(c, h, ev, {}, 0.0, false, &s, f);
        return f;
    };
    const auto ref = go(1);
    CHECK(ref.size() > 10);
    CHECK(same_fills(ref, go(1000)));
    CHECK(same_fills(ref, go(100'000)));
    CHECK_FALSE(same_fills(ref, go(0)));
    CHECK_FALSE(same_fills(ref, go(100'001)));
}

TEST_CASE("backtest: settings in basis points equal the same settings in ticks") {
    const std::vector<Event> ev = synth_events();
    const EvtHeader h = make_evt_header(kDate, "TEST", 0.1, 0.001, ev.size());
    DayConfig bp = day_cfg();
    bp.as.gamma = 123;  // ignored
    bp.bp.gamma = 0.02;
    bp.bp.requote = 0.0;
    bp.bp.extra = true;
    std::vector<FillRow> fa, fb;
    const DayResult a = run_day(bp, h, ev, {}, 0.05, false, nullptr, fa);
    REQUIRE(a.started);
    const double per_bp = a.mid_start * 1e-4;
    CHECK(a.gamma_ticks == 0.02 / per_bp);
    CHECK(a.extra_ticks == 0.05 * per_bp);
    CHECK(a.requote_ticks == 1.0);  // the minimum
    CHECK(fa.size() > 10);
    DayConfig t = day_cfg();
    t.as.gamma = a.gamma_ticks;
    t.as.requote_ticks = a.requote_ticks;
    const DayResult b = run_day(t, h, ev, {}, a.extra_ticks, false, nullptr, fb);
    CHECK(same_fills(fa, fb));
    CHECK(a.eq_final == b.eq_final);
    CHECK(b.gamma_ticks == a.gamma_ticks);

    bp.bp.requote = 3.0;
    CHECK(run_day(bp, h, ev, {}, 0.05, false, nullptr, fa).requote_ticks == std::max(1.0, 3.0 * per_bp));

    // Only the warm-up decides the conversion: later prices do not change it.
    std::vector<Event> later = ev;
    for (Event& e : later)
        if (e.local_ts_us > a.start_ts) e.price_ticks += 50;
    const DayResult c = run_day(bp, h, later, {}, 0.05, false, nullptr, fb);
    CHECK(c.mid_start == a.mid_start);
    CHECK(c.extra_ticks == a.extra_ticks);
}

TEST_CASE("fill_match: success and failure flags") {
    const auto go = [](FillMatchConfig c, auto fn) {
        const FillMatchResult r = match_fills(c, fn);
        REQUIRE(!r.evals.empty());
        return r;
    };
    FillMatchConfig c;
    c.target = 500;
    const auto falling = [](double x) { return static_cast<std::uint64_t>(10'000.0 / (1.0 + x)); };
    FillMatchResult r = go(c, falling);
    CHECK(r.matched());
    CHECK(r.allowed_diff == 5);
    CHECK(r.fills >= 495);
    CHECK(r.fills <= 505);
    CHECK(r.fills == falling(r.extra));
    CHECK(r.extra == r.evals.back().extra);

    // AS already at or below the target: one run, flagged.
    for (const std::uint64_t n : {std::uint64_t{499}, std::uint64_t{500}}) {
        r = go(c, [n](double) { return n; });
        CHECK(r.status == FillMatchStatus::AsAtOrBelowTarget);
        CHECK_FALSE(r.matched());
        CHECK(r.evals.size() == 1);
    }
    // Capped: never falls far enough, and never evaluated beyond max_extra.
    c.max_extra = 10.0;
    r = go(c, [](double x) { return static_cast<std::uint64_t>(2000.0 - x); });
    CHECK(r.status == FillMatchStatus::Capped);
    CHECK(r.fills == 1990);
    CHECK(r.extra == 10.0);
    // Step function over the target: monotone, no match within the iteration limit.
    c.max_extra = 4096.0;
    r = go(c, [](double x) { return std::uint64_t{x < 5.3 ? 900u : 100u}; });
    CHECK(r.status == FillMatchStatus::IterLimit);
    CHECK(r.monotone);
    // Non-monotone without a match.
    r = go(c, [](double x) { return std::uint64_t{x < 1 ? 900u : x < 2 ? 1200u : x < 5 ? 800u : 100u}; });
    CHECK(r.status == FillMatchStatus::NonMonotone);
    CHECK_FALSE(r.monotone);
}

TEST_CASE("backtest: fill gate off, always passing or without a fresh prediction is plain AS") {
    const auto ev = long_day();
    const EvtHeader h = make_evt_header(kDate, "TEST", 0.1, 0.001, ev.size());
    const Ts t0 = ev.front().local_ts_us, t1 = ev.back().local_ts_us;
    DayConfig c = day_cfg();
    std::vector<FillRow> plain, f;
    const DayResult base = run_day(c, h, ev, {}, 0.0, false, nullptr, plain);
    REQUIRE(base.maker_fills > 10);

    const auto bad = [](Ts, int) { return -9.0f; };
    SigStream s = make_fill_sig(t0, t1, bad);
    DayResult r = run_day(c, h, ev, {}, 0.0, false, &s, f);  // gate off: the file has no effect
    CHECK(same_fills(plain, f));
    CHECK(r.eq_final == base.eq_final);
    CHECK(r.gate.predicted == 0);

    c.as.gate.on = true;
    c.as.gate.min_net_bp = -9.0;
    r = run_day(c, h, ev, {}, 0.0, false, &s, f);  // at the threshold: quoted
    CHECK(same_fills(plain, f));
    CHECK(r.gate.predicted > 0);
    CHECK(r.gate.flips == 0);

    c.as.gate.min_net_bp = -5.0;
    SigStream old = make_fill_sig(t0, base.start_ts - 1'000'000, bad);
    r = run_day(c, h, ev, {}, 0.0, false, &old, f);
    CHECK(same_fills(plain, f));
    CHECK(r.gate.predicted == 0);

    // Predictions below the threshold throughout: only decisions before the first visible
    // record could quote, and there are none.
    r = run_day(c, h, ev, {}, 0.0, false, &s, f);
    CHECK(r.maker_fills == 0);
    CHECK(r.gate.withheld[0] == r.gate.predicted);
    CHECK(r.gate.withheld[1] == r.gate.predicted);
}

TEST_CASE("backtest: the fill gate withdraws one side, and lets inventory out") {
    const auto ev = long_day();
    const EvtHeader h = make_evt_header(kDate, "TEST", 0.1, 0.001, ev.size());
    const Ts t0 = ev.front().local_ts_us, t1 = ev.back().local_ts_us;
    DayConfig c = day_cfg();
    c.as.gate.on = true;
    // The ask is always below the threshold, so it may only sell down from above the fraction.
    SigStream s = make_fill_sig(t0, t1, [](Ts, int side) { return side == 0 ? 1.0f : -1.0f; });
    std::vector<FillRow> f;
    std::vector<TraceRow> tr;
    const DayResult r = run_day(c, h, ev, {}, 0.0, false, &s, f, &tr);
    CHECK((r.ledger_ok && r.engine_ok && r.qmax_ok && r.decomp_ok));
    int sells = 0;
    for (const FillRow& x : f) {
        if (x.src == FillSource::Liquidation || x.side == Side::Bid) continue;
        ++sells;
        // Position at the last decision whose cancel would have arrived before this sale.
        Qty pos = 0;
        for (const TraceRow& t : tr)
            if (t.ts + c.exec.latency.cancel_us <= x.exch_ts) pos = t.position;
        CHECK(2 * pos > r.q_max);
    }
    CHECK(sells > 0);
    CHECK(r.gate.overrides > 0);
}

TEST_CASE("backtest: a fill prediction is not used before it is available") {
    const auto ev = long_day();
    const EvtHeader h = make_evt_header(kDate, "TEST", 0.1, 0.001, ev.size());
    const Ts t0 = ev.front().local_ts_us, t1 = ev.back().local_ts_us;
    DayConfig c = day_cfg();
    std::vector<FillRow> f;
    const DayResult base = run_day(c, h, ev, {}, 0.0, false, nullptr, f);
    const Ts cut = (base.start_ts + t1) / 2 / 100'000 * 100'000;
    c.as.gate.on = true;
    for (const Ts latency : {Ts{1}, Ts{1000}, Ts{100'000}, Ts{150'000}}) {
        std::vector<TraceRow> a, b;
        // Passing throughout, against failing from the record stamped `cut` on.
        SigStream pass = make_fill_sig(t0, t1, [](Ts, int) { return 1.0f; }, latency);
        SigStream fail = make_fill_sig(t0, t1, [&](Ts t, int) { return t >= cut ? -1.0f : 1.0f; }, latency);
        run_day(c, h, ev, {}, 0.0, false, &pass, f, &a);
        run_day(c, h, ev, {}, 0.0, false, &fail, f, &b);
        REQUIRE(a.size() == b.size());
        const Ts first = (cut + latency + 99'999) / 100'000 * 100'000;  // first decision that may know it
        bool seen = false;
        for (std::size_t i = 0; i < a.size(); ++i) {
            if (a[i].ts < first) REQUIRE((a[i].bid == b[i].bid && a[i].ask == b[i].ask && a[i].equity == b[i].equity));
            if (a[i].ts == first) {
                seen = true;
                CHECK((a[i].bid != kNoBid && a[i].ask != kNoAsk));
                CHECK((b[i].bid == kNoBid || b[i].ask == kNoAsk));  // and it is used as soon as it is
            }
        }
        CHECK(seen);
    }
}
