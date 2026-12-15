#include <doctest/doctest.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

#include "mmsim/sig_file.hpp"
#include "mmsim/sig_stream.hpp"

using namespace mmsim;

namespace {

template <class T>
void put(std::vector<std::byte>& b, std::size_t off, T v) {
    std::memcpy(b.data() + off, &v, sizeof(T));
}

// Builds a .sig image in memory (v1 or v2).
std::vector<std::byte> make_sig(std::uint32_t version, const std::vector<SigRecord>& recs, std::int64_t header_n = -1) {
    const std::size_t h = version == 2 ? kSigV2HeaderBytes : kSigV1HeaderBytes;
    std::vector<std::byte> b(h + recs.size() * kSigRecordBytes, std::byte{0});
    std::memcpy(b.data(), kSigMagic, 8);
    put<std::uint32_t>(b, 8, version);
    put<std::uint32_t>(b, 12, 20250601u);
    std::memcpy(b.data() + 16, "ETHUSDT", 7);
    if (version == 2) {
        put<std::int64_t>(b, 32, 5'000'000);
        put<std::int64_t>(b, 40, 1000);
        put<std::uint64_t>(b, 48, header_n < 0 ? recs.size() : static_cast<std::uint64_t>(header_n));
        std::memcpy(b.data() + 56, "m1", 2);
    }
    for (std::size_t i = 0; i < recs.size(); ++i) {
        put<std::int64_t>(b, h + i * 16, recs[i].ts_us);
        put<float>(b, h + i * 16 + 8, recs[i].value);
    }
    return b;
}

}  // namespace

TEST_CASE("sig_stream: nothing visible before ts + latency, exact boundary is inclusive") {
    const auto img = make_sig(2, {{1000, 0.5f}, {2000, -0.25f}});
    SigStream s;
    REQUIRE(s.load(img, 1000));
    CHECK(s.meta().version == 2);
    CHECK(std::string_view(s.meta().symbol) == "ETHUSDT");
    CHECK(s.meta().horizon_us == 5'000'000);
    CHECK(std::string_view(s.meta().model_id) == "m1");
    CHECK_FALSE(s.valid());
    CHECK(s.value() == 0.0);

    // A record stamped T is not visible at T, nor at T + latency - 1 ...
    CHECK_FALSE(s.advance_to(1000));
    CHECK_FALSE(s.advance_to(1999));
    CHECK_FALSE(s.valid());
    // ... and is visible at exactly T + latency.
    CHECK(s.advance_to(2000));
    CHECK(s.valid());
    CHECK(s.value() == 0.5);
    CHECK(s.feature_ts() == 1000);
    CHECK(s.visible_ts() == 2000);
    // The second record (visible at 3000) must not leak at 2999.
    CHECK_FALSE(s.advance_to(2999));
    CHECK(s.value() == 0.5);
    CHECK(s.advance_to(3000));
    CHECK(s.value() == -0.25);
    CHECK_FALSE(s.advance_to(1'000'000));
    CHECK(s.consumed() == 2);
}

TEST_CASE("sig_stream: zero latency, jumps over several records, duplicate ts, no rewind") {
    const auto img = make_sig(1, {{10, 1.f}, {20, 2.f}, {20, 3.f}, {30, 4.f}});
    SigStream s;
    REQUIRE(s.load(img, 0));
    CHECK(s.meta().version == 1);
    CHECK(s.advance_to(25));
    CHECK(s.value() == 3.0);  // last record with visible_ts <= t wins
    CHECK(s.consumed() == 3);
    CHECK_FALSE(s.advance_to(5));  // earlier t: nothing changes
    CHECK(s.value() == 3.0);
    s.reset();
    CHECK_FALSE(s.valid());
    CHECK(s.advance_to(10));
    CHECK(s.value() == 1.0);
}

TEST_CASE("sig_stream: staleness measured from feature time") {
    const auto img = make_sig(2, {{1000, 0.5f}});
    SigStream s;
    REQUIRE(s.load(img, 1000));
    CHECK(s.stale(5000, 1'000'000));  // no value yet
    s.advance_to(2000);
    CHECK(s.fresh(2000, 1000));          // age 1000 == max: fresh
    CHECK(s.stale(2001, 1000));          // age 1001 > max
    CHECK(s.fresh(500'000, 1'000'000));
}

TEST_CASE("sig_stream: rejects malformed files") {
    SigStream s;
    std::vector<std::byte> small(10);
    CHECK_FALSE(s.load(small, 0));

    auto bad_magic = make_sig(2, {{1, 0.f}});
    bad_magic[0] = std::byte{'X'};
    CHECK_FALSE(s.load(bad_magic, 0));

    auto bad_ver = make_sig(1, {{1, 0.f}});
    put<std::uint32_t>(bad_ver, 8, 7u);
    CHECK_FALSE(s.load(bad_ver, 0));

    CHECK_FALSE(s.load(make_sig(2, {{1, 0.f}}, 2), 0));            // n_records mismatch
    CHECK_FALSE(s.load(make_sig(2, {{5, 0.f}, {4, 0.f}}), 0));     // decreasing ts
    CHECK_FALSE(s.load(make_sig(2, {{-1, 0.f}}), 0));              // negative ts
    float nan;
    const std::uint32_t qnan = 0x7fc00000u;
    std::memcpy(&nan, &qnan, 4);
    CHECK_FALSE(s.load(make_sig(2, {{1, nan}}), 0));               // non-finite
    CHECK_FALSE(s.load(make_sig(2, {{1, 0.f}}), -1));              // negative latency

    auto torn = make_sig(1, {{1, 0.f}});
    torn.pop_back();
    CHECK_FALSE(s.load(torn, 0));
    CHECK_FALSE(s.error().empty());
    CHECK(s.size() == 0);
    CHECK_FALSE(s.advance_to(1'000'000));  // a failed load never yields values
}

TEST_CASE("sig_stream: reads the fixture written by python/mmml/ml/sigio.py") {
    // Written by python/tests/test_sigio.py (FIXTURE_*), which also asserts these exact bytes.
    SigStream s;
    std::string err;
    REQUIRE_MESSAGE(load_sig_file("cpp/tests/fixtures/sig_v2_roundtrip.sig", 1000, s, err), err);
    const SigMeta& m = s.meta();
    CHECK(m.version == 2);
    CHECK(m.date == 20250601u);
    CHECK(std::string_view(m.symbol) == "BTCUSDT");
    CHECK(m.horizon_us == 1'000'000);
    CHECK(m.model_latency_us == 1000);
    CHECK(std::string_view(m.model_id) == "fixture_model_v2");
    CHECK(m.model_sha256[0] == 0x26);  // sha256("mmsim sig fixture") = 2656edc3...
    CHECK(m.model_sha256[1] == 0x56);
    CHECK(m.model_sha256[2] == 0xed);
    CHECK(m.model_sha256[3] == 0xc3);
    REQUIRE(s.size() == 5);
    const std::int64_t ts[5] = {1'000'000, 1'100'000, 1'100'000, 1'200'000, 5'000'000};
    const float val[5] = {0.5f, -0.25f, 0.125f, 1.5e-4f, -3.0e-5f};
    for (std::size_t i = 0; i < 5; ++i) {
        CHECK(s.record(i).ts_us == ts[i]);
        CHECK(s.record(i).value == val[i]);
    }
    CHECK_FALSE(s.advance_to(1'000'999));
    CHECK(s.advance_to(1'101'000));
    CHECK(s.value() == static_cast<double>(0.125f));
    CHECK(s.feature_ts() == 1'100'000);

    SigStream missing;
    CHECK_FALSE(load_sig_file("cpp/tests/fixtures/does_not_exist.sig", 0, missing, err));
}

TEST_CASE("sig_stream: wrong day or symbol fails to load") {
    const auto img = make_sig(2, {{1000, 0.5f}});  // 20250601 ETHUSDT
    SigStream s;
    CHECK(s.load(img, 1000, 20250601u, "ETHUSDT"));
    CHECK(s.size() == 1);
    CHECK_FALSE(s.load(img, 1000, 20250602u, "ETHUSDT"));
    CHECK(s.size() == 0);
    CHECK(s.meta().version == 0);
    CHECK_FALSE(s.advance_to(1'000'000));
    CHECK_FALSE(s.load(img, 1000, 20250601u, "BTCUSDT"));
    CHECK_FALSE(s.load(img, 1000, 20250601u, "ETHUSD"));  // prefix is not a match
    CHECK_FALSE(s.error().empty());

    std::string err;
    CHECK(load_sig_file("cpp/tests/fixtures/sig_v2_roundtrip.sig", 1000, 20250601u, "BTCUSDT", s, err));
    CHECK_FALSE(load_sig_file("cpp/tests/fixtures/sig_v2_roundtrip.sig", 1000, 20250601u, "ETHUSDT", s, err));
    CHECK(err.find("symbol") != std::string::npos);
    CHECK_FALSE(load_sig_file("cpp/tests/fixtures/sig_v2_roundtrip.sig", 1000, 20250501u, "BTCUSDT", s, err));
    CHECK(err.find("date") != std::string::npos);
}

TEST_CASE("sig_stream: default max age is grid + latency; a value from before a gap is not fresh") {
    constexpr std::int64_t lat = 1000;
    constexpr std::int64_t max_age = sig_default_max_age_us(lat);
    static_assert(max_age == 101'000);
    // 100 ms grid, then a 5 s reconnect gap with no records, then the grid resumes.
    const auto img = make_sig(2, {{0, 0.1f}, {100'000, 0.2f}, {5'100'000, 0.3f}});
    SigStream s;
    REQUIRE(s.load(img, lat, 20250601u, "ETHUSDT"));
    s.advance_to(100'000 + lat);
    CHECK(s.fresh(100'000 + lat, max_age));
    // On a live grid the next record would arrive by 200'000 + lat; the old one stays fresh
    // exactly up to feature_ts + max_age and is stale one microsecond later.
    CHECK_FALSE(s.advance_to(100'000 + max_age));
    CHECK(s.fresh(100'000 + max_age, max_age));
    CHECK(s.stale(100'000 + max_age + 1, max_age));
    // Inside the gap the pre-gap value is still the current value, but it is not fresh.
    CHECK_FALSE(s.advance_to(3'000'000));
    CHECK(s.value() == static_cast<double>(0.2f));
    CHECK(s.stale(3'000'000, max_age));
    // After the gap the first new record is fresh again once visible.
    CHECK(s.stale(5'100'000 + lat - 1, max_age));  // still the pre-gap value
    CHECK(s.advance_to(5'100'000 + lat));
    CHECK(s.fresh(5'100'000 + lat, max_age));
}

TEST_CASE("sig_stream: version 3 written by Python, interpolated at the quoted distance") {
    std::vector<std::byte> img;
    std::string err;
    REQUIRE(read_file_bytes("cpp/tests/fixtures/sig_v3_roundtrip.sig", img, err));
    SigStream s;
    REQUIRE(s.load(img, 1000, 20250601, "BTCUSDT"));
    CHECK(s.meta().version == 3);
    CHECK(s.meta().n_nodes == 3);
    CHECK(s.meta().horizon_us == 1'000'000);
    CHECK(std::string_view(s.meta().model_id) == "fixture_model_v2");
    CHECK(s.has_fill_net());
    REQUIRE(s.size() == 2);
    s.advance_to(1'000'999);
    CHECK_FALSE(s.valid());  // same latency rule as every version
    s.advance_to(1'001'000);
    REQUIRE(s.valid());
    CHECK(s.value() == 0.0);
    // Nodes 0, 1, 4 bp around the mid 966841.5: bid -3, -2, 1 and ask 0.5, 0.25, -0.5.
    const double mid = 966841.5;
    const auto bid = [&](double d) { return s.fill_net_bp(0, mid / (1 + d * 1e-4)); };
    const auto ask = [&](double d) { return s.fill_net_bp(1, mid / (1 - d * 1e-4)); };
    CHECK(bid(0) == doctest::Approx(-3.0));
    CHECK(bid(0.5) == doctest::Approx(-2.5));
    CHECK(bid(1) == doctest::Approx(-2.0));
    CHECK(bid(2.5) == doctest::Approx(-0.5));
    CHECK(bid(50) == 1.0);
    CHECK(bid(-3) == -3.0);
    CHECK(ask(2.5) == doctest::Approx(-0.125));
    CHECK(ask(9) == -0.5);
    s.advance_to(1'101'000);
    CHECK(s.fill_net_bp(0, mid) == -4.0);

    const auto bad = [&](std::size_t off, auto v) {
        auto b = img;
        put(b, off, v);
        SigStream t;
        return !t.load(b, 1000) && t.size() == 0;
    };
    CHECK(bad(120, std::uint32_t{0}));
    CHECK(bad(120, std::uint32_t{65}));
    CHECK(bad(120, std::uint32_t{2}));
    CHECK(bad(48, std::uint64_t{3}));
    CHECK(bad(132, 0.0f));                                         // distances not increasing
    CHECK(bad(140 + 8, 0.0f));                                     // mid
    CHECK(bad(140 + 16, std::numeric_limits<float>::infinity()));  // a prediction
    img.resize(135);
    CHECK_FALSE(s.load(img, 1000));
}
