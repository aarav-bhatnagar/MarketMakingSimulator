#include <doctest/doctest.h>

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "test_tmp.hpp"
#include "mmsim/event_reader.hpp"
#include "mmsim/synth.hpp"

using namespace mmsim;

namespace {
std::string temp_path(const char* name) {
    return (test_tmp_dir() / name).string();
}
}  // namespace

TEST_CASE("event_reader round-trip with a synthetic file") {
    SynthConfig cfg;
    cfg.n_events = 200'000;
    cfg.seed = 3;
    const auto evs = make_synthetic_events(cfg);
    const std::string path = temp_path("mmsim_test_roundtrip.evt");
    std::string err;
    const EvtHeader h = make_evt_header(20241201, "BTCUSDT", 0.1, 0.001, 0);
    REQUIRE(write_evt(path, h, evs, err));
    CHECK(std::filesystem::file_size(path) == 64 + 32 * evs.size());

    SUBCASE("streaming in chunks") {
        EventReader r(4096);  // not a divisor of n: exercises the short last chunk
        REQUIRE(r.open(path));
        CHECK(r.symbol() == "BTCUSDT");
        CHECK(r.header().date == 20241201u);
        CHECK(r.header().tick_size == 0.1);
        CHECK(r.header().lot_size == 0.001);
        CHECK(r.header().n_events == evs.size());
        std::size_t i = 0;
        bool equal = true;
        for (auto chunk = r.next_chunk(); !chunk.empty(); chunk = r.next_chunk()) {
            for (const Event& e : chunk) {
                if (i >= evs.size() || std::memcmp(&e, &evs[i], sizeof(Event)) != 0) equal = false;
                ++i;
            }
        }
        CHECK(equal);
        CHECK(i == evs.size());
        CHECK(r.error().empty());
        CHECK(r.events_remaining() == 0);
    }
    SUBCASE("load whole file") {
        EvtHeader h2{};
        std::vector<Event> back;
        REQUIRE(load_evt(path, h2, back, err));
        REQUIRE(back.size() == evs.size());
        CHECK(std::memcmp(back.data(), evs.data(), evs.size() * sizeof(Event)) == 0);
    }
    std::filesystem::remove(path);
}

TEST_CASE("event_reader byte layout matches the Python struct '<8sII16sddQ8x'") {
    // Hand-build the bytes exactly as Python's struct.pack would.
    unsigned char buf[64 + 32] = {};
    std::memcpy(buf, "MMEVT001", 8);
    const std::uint32_t ver = 1, date = 20251101;
    std::memcpy(buf + 8, &ver, 4);
    std::memcpy(buf + 12, &date, 4);
    std::memcpy(buf + 16, "ETHUSDT", 7);
    const double tick = 0.01, lot = 0.001;
    const std::uint64_t n = 1;
    std::memcpy(buf + 32, &tick, 8);
    std::memcpy(buf + 40, &lot, 8);
    std::memcpy(buf + 48, &n, 8);
    const std::int64_t lts = 1761955201326225, ets = 1761955200491000, qty = 1256;
    const std::int32_t px = 1095573;
    std::memcpy(buf + 64, &lts, 8);
    std::memcpy(buf + 72, &ets, 8);
    std::memcpy(buf + 80, &qty, 8);
    std::memcpy(buf + 88, &px, 4);
    buf[92] = 0;  // book
    buf[93] = 1;  // ask
    buf[94] = kSnapshot | kBatchLast;
    const std::string path = temp_path("mmsim_test_layout.evt");
    {
        std::ofstream f(path, std::ios::binary);
        f.write(reinterpret_cast<const char*>(buf), sizeof buf);
    }
    EventReader r;
    REQUIRE(r.open(path));
    CHECK(r.symbol() == "ETHUSDT");
    CHECK(r.header().tick_size == 0.01);
    auto c = r.next_chunk();
    REQUIRE(c.size() == 1);
    CHECK(c[0].local_ts_us == lts);
    CHECK(c[0].exch_ts_us == ets);
    CHECK(c[0].qty_lots == qty);
    CHECK(c[0].price_ticks == px);
    CHECK(c[0].is_book());
    CHECK(c[0].side == 1);
    CHECK(c[0].is_snapshot());
    CHECK(c[0].is_batch_last());
    r.close();
    std::filesystem::remove(path);
}

TEST_CASE("event_reader rejects bad files") {
    std::string err;
    const std::string path = temp_path("mmsim_test_bad.evt");
    EventReader r;
    SUBCASE("missing file") { CHECK_FALSE(r.open(temp_path("mmsim_does_not_exist.evt"))); }
    SUBCASE("bad magic") {
        EvtHeader h = make_evt_header(20250101, "X", 1, 1, 0);
        h.magic[0] = 'X';
        REQUIRE(write_evt(path, h, {}, err));
        CHECK_FALSE(r.open(path));
        CHECK(r.error().find("magic") != std::string::npos);
    }
    SUBCASE("bad version") {
        EvtHeader h = make_evt_header(20250101, "X", 1, 1, 0);
        h.version = 2;
        REQUIRE(write_evt(path, h, {}, err));
        CHECK_FALSE(r.open(path));
    }
    SUBCASE("truncated body") {
        std::vector<Event> evs(10);
        REQUIRE(write_evt(path, make_evt_header(20250101, "X", 1, 1, 0), evs, err));
        std::filesystem::resize_file(path, 64 + 32 * 9 + 5);
        CHECK_FALSE(r.open(path));
        CHECK(r.error().find("size") != std::string::npos);
    }
    SUBCASE("truncated header") {
        { std::ofstream f(path, std::ios::binary); f.write("MMEVT001", 8); }
        CHECK_FALSE(r.open(path));
    }
    r.close();
    std::filesystem::remove(path);
}
