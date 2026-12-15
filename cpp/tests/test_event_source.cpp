// Streaming a day must not change it: every chunk size gives the same order of events, the
// same scan and the same backtest as the whole day in memory.
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <random>
#include <string>
#include <vector>

#include <doctest/doctest.h>

#include "test_tmp.hpp"
#include "../apps/evt_stream.hpp"
#include "mmsim/backtest.hpp"
#include "mmsim/event_reader.hpp"
#include "mmsim/event_source.hpp"
#include "mmsim/level_index.hpp"
#include "mmsim/synth.hpp"

using namespace mmsim;

namespace {

Event ev(EventType t, Ts local, Ts exch, Px px, std::uint8_t flags = 0) {
    Event e{};
    e.local_ts_us = local;
    e.exch_ts_us = exch;
    e.qty_lots = 1;
    e.price_ticks = px;
    e.type = static_cast<std::uint8_t>(t);
    e.flags = flags;
    return e;
}

std::vector<Px> order_of(EventSource& src) {
    std::vector<Px> o;
    std::vector<Event> carry;
    src.rewind();
    for_each_trades_first(src, carry, [&](const Event& e) { o.push_back(e.price_ticks); });
    return o;
}

DayScan scan_of(std::span<const Event> day, std::size_t chunk) {
    SpanSource src(day, chunk);
    DayScanner s;
    for (auto ch = src.next_chunk(); !ch.empty(); ch = src.next_chunk()) s.add(ch);
    return s.finish();
}

bool same_scan(const DayScan& a, const DayScan& b) {
    return a.n_events == b.n_events && a.first_ts == b.first_ts && a.last_ts == b.last_ts && a.gaps == b.gaps;
}

// Compares every result that mmsim writes out.
void check_same(const DayResult& a, const DayResult& b, const std::vector<FillRow>& fa, const std::vector<FillRow>& fb) {
    CHECK(a.events == b.events);
    CHECK(a.eq_final == b.eq_final);
    CHECK(a.inventory_pnl == b.inventory_pnl);
    CHECK(a.k_used == b.k_used);
    CHECK(a.median_touch == b.median_touch);
    CHECK(a.end_ts == b.end_ts);
    CHECK(a.decisions == b.decisions);
    CHECK(a.st.gaps == b.st.gaps);
    CHECK(a.st.gap_cancels == b.st.gap_cancels);
    CHECK(a.ss.uniform_picks == b.ss.uniform_picks);
    CHECK(a.ss.snapshot_levels_cleared == b.ss.snapshot_levels_cleared);
    const auto &sa = a.pf.series(), &sb = b.pf.series();
    bool same = sa.size() == sb.size() && fa.size() == fb.size();
    for (std::size_t i = 0; same && i < sa.size(); ++i)
        same = sa[i].ts == sb[i].ts && sa[i].equity == sb[i].equity && sa[i].position == sb[i].position;
    for (std::size_t i = 0; same && i < fa.size(); ++i)
        same = fa[i].local_ts == fb[i].local_ts && fa[i].exch_ts == fb[i].exch_ts && fa[i].id == fb[i].id &&
               fa[i].px == fb[i].px && fa[i].qty == fb[i].qty && fa[i].mid == fb[i].mid &&
               fa[i].mid_after == fb[i].mid_after && fa[i].src == fb[i].src;
    CHECK(same);
}

constexpr std::uint32_t kDate = 20241201;

// Two reconnects and times on the header date; a group mixes books and trades.
std::vector<Event> gap_day() {
    SynthConfig s;
    s.seed = 5;
    s.n_events = 300'000;
    s.p_jump = 0;
    s.p_reconnect = 2e-4;
    return make_synthetic_events(s);
}

DayConfig day_cfg() {
    DayConfig c;
    c.warmup_us = kMinuteUs;
    c.as.order_notional = 100.0;
    c.exec.fees.maker_bps = 1.0;
    return c;
}

}  // namespace

TEST_CASE("event source: a chunk boundary inside a group, a snapshot block or a gap changes nothing") {
    constexpr auto B = EventType::Book;
    constexpr auto T = EventType::Trade;
    // px is the file position, so the order can be read off directly.
    const std::vector<Event> day = {
        ev(B, 100, 90, 1, kSnapshot), ev(B, 100, 90, 2, kSnapshot),                                // initial book
        ev(B, 200, 190, 3), ev(T, 200, 191, 4), ev(B, 200, 190, 5), ev(T, 200, 192, 6),            // group, exch split
        ev(B, 300, 290, 7),                                                                        // last row before the gap
        ev(T, 400, 390, 8),                                                                        // trade in the gap
        ev(B, 500, 490, 9, kSnapshot), ev(B, 500, 490, 10, kSnapshot), ev(T, 500, 480, 11),        // snapshot block
        ev(B, 510, 490, 12, kSnapshot), ev(B, 600, 590, 13), ev(T, 600, 590, 14), ev(B, 700, 690, 15),
        ev(B, 800, 790, 16, kSnapshot), ev(B, 800, 790, 17, kSnapshot)};                           // ends in a block
    const std::vector<Px> want = {1, 2, 4, 6, 3, 5, 7, 8, 11, 9, 10, 12, 14, 13, 15, 16, 17};
    const std::vector<GapRange> gaps = {{300, 510}, {700, 800}};
    for (std::size_t chunk = 0; chunk <= day.size() + 1; ++chunk) {
        CAPTURE(chunk);
        SpanSource src(day, chunk);
        CHECK(order_of(src) == want);
        CHECK(order_of(src) == want);  // rewound
        const DayScan s = scan_of(day, chunk);
        CHECK(s.n_events == day.size());
        CHECK(s.first_ts == 100);
        CHECK(s.last_ts == 800);
        CHECK(s.gaps == gaps);
    }
    SpanSource none(std::span<const Event>{});
    CHECK(order_of(none).empty());
}

TEST_CASE("event source: the look-ahead hook runs once per event, in file order") {
    const auto day = gap_day();
    SpanSource src(day, 1000);
    std::vector<Event> carry;
    std::size_t calls = 0;
    bool in_order = true;
    for_each_trades_first(src, carry, [](const Event&) {}, [&](std::span<const Event> next) {
        in_order = in_order && std::memcmp(&next.front(), &day[calls], sizeof(Event)) == 0;
        ++calls;
    });
    CHECK(calls == day.size());
    CHECK(in_order);
}

TEST_CASE("event source: a streamed backtest equals the one in memory for every cancel model") {
    const auto day = gap_day();
    const EvtHeader h = make_evt_header(kDate, "TEST", 0.1, 0.001, day.size());
    const DayScan whole = scan_of(day, 0);
    REQUIRE(whole.gaps.size() >= 2);
    for (CancelModel m : {CancelModel::Uniform, CancelModel::Front, CancelModel::Back}) {
        CAPTURE(to_string(m));
        DayConfig c = day_cfg();
        c.exec.cancel_model = m;
        std::vector<FillRow> f0, f1;
        const DayResult a = run_day(c, h, day, whole.gaps, 0.0, false, nullptr, f0);
        REQUIRE(a.maker_fills > 0);
        REQUIRE(a.st.gap_cancels > 0);
        for (std::size_t chunk : {std::size_t{1}, std::size_t{7}, std::size_t{4096}}) {
            CAPTURE(chunk);
            REQUIRE(same_scan(scan_of(day, chunk), whole));
            SpanSource src(day, chunk);
            const DayResult b = run_day(c, h, src, whole, 0.0, false, nullptr, f1);
            CHECK(b.events == day.size());
            check_same(a, b, f0, f1);
        }
    }
}

TEST_CASE("evt file source: chunks, time limit, rewind, wrong date and short file") {
    const auto day = gap_day();
    const std::string path = (test_tmp_dir() / "mmsim_evt_stream_test.evt").string();
    std::string err;
    REQUIRE(write_evt(path, make_evt_header(kDate, "TEST", 0.1, 0.001, 0), day, err));
    const auto read_all = [](app::EvtFileSource& s) {
        std::vector<Event> v;
        s.rewind();
        for (auto ch = s.next_chunk(); !ch.empty(); ch = s.next_chunk()) v.insert(v.end(), ch.begin(), ch.end());
        return v;
    };
    const auto same = [](const std::vector<Event>& a, std::span<const Event> b) {
        return a.size() == b.size() && std::memcmp(a.data(), b.data(), b.size_bytes()) == 0;
    };
    {
        app::EvtFileSource src(777);
        REQUIRE(src.open(path));
        CHECK(same(read_all(src), day));
        DayScan s;
        REQUIRE(app::scan_day(src, s, err) == app::ScanResult::Ok);
        CHECK(same_scan(s, scan_of(day, 0)));
        // The limit keeps events up to and including first + limit, and works again after rewind.
        const Ts limit = day[day.size() / 2].local_ts_us - day.front().local_ts_us;
        std::size_t n = 0;
        while (n < day.size() && day[n].local_ts_us <= day.front().local_ts_us + limit) ++n;
        src.limit(limit);
        CHECK(same(read_all(src), std::span(day).first(n)));
        CHECK(same(read_all(src), std::span(day).first(n)));
        REQUIRE(app::scan_day(src, s, err) == app::ScanResult::Ok);
        CHECK(same_scan(s, scan_of(std::span(day).first(n), 0)));
    }
    {
        app::EvtFileSource src;
        REQUIRE(src.open(path));
        // Cut the file after the header was checked: the pass must end in an error.
        std::filesystem::resize_file(path, sizeof(EvtHeader) + 1000 * sizeof(Event));
        DayScan s;
        CHECK(app::scan_day(src, s, err) == app::ScanResult::ReadError);
        CHECK_FALSE(src.error().empty());
        const DayResult r = [&] {
            std::vector<FillRow> f;
            return run_day(day_cfg(), src.header(), src, scan_of(day, 0), 0.0, false, nullptr, f);
        }();
        CHECK(r.events < day.size());
    }
    REQUIRE(write_evt(path, make_evt_header(20241202, "TEST", 0.1, 0.001, 0), day, err));
    {
        app::EvtFileSource src;
        REQUIRE(src.open(path));
        DayScan s;
        CHECK(app::scan_day(src, s, err) == app::ScanResult::WrongDate);
    }
    std::filesystem::remove(path);
}

TEST_CASE("level index equals std::map over the whole price range") {
    LevelIndex idx;
    std::map<std::pair<int, Px>, std::uint32_t> ref;
    std::mt19937_64 rng(3);
    const Px edge[] = {1, 4095, 4096, 4097, kNoAsk - 1, 1 << 20};
    for (std::uint32_t k = 0; k < 20'000; ++k) {
        const Px base = edge[rng() % 6];
        const Px px = base > 10'000 && base < kNoAsk - 1 ? base + static_cast<Px>(rng() % 100'000) : base;
        const Side s = static_cast<Side>(rng() & 1);
        const auto it = ref.find({static_cast<int>(s), px});
        REQUIRE(idx.find(s, px) == (it == ref.end() ? LevelIndex::kEmpty : it->second));
        if (rng() & 1) {
            idx.set(s, px, k);
            ref[{static_cast<int>(s), px}] = k;
        }
    }
    CHECK(idx.find(Side::Bid, -5) == LevelIndex::kEmpty);
    idx.clear();
    for (const auto& [key, v] : ref) REQUIRE(idx.find(static_cast<Side>(key.first), key.second) == LevelIndex::kEmpty);
}
