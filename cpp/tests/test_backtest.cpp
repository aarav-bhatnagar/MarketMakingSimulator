#include <cstring>
#include <vector>

#include <doctest/doctest.h>

#include "mmsim/backtest.hpp"
#include "mmsim/evt_slice.hpp"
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
SigStream make_sig(Ts t0, Ts t1, Fn&& value) {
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
    REQUIRE(s.load(b, 1000, kDate, "TEST"));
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
