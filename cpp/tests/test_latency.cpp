#include <doctest/doctest.h>

#include "mmsim/latency.hpp"

using namespace mmsim;

TEST_CASE("latency: defaults (5 ms entry, 1 ms model)") {
    Latency l;
    CHECK(l.arrival(1000, 1, false) == 6000);
    CHECK(l.signal_visible(1000) == 2000);
}

TEST_CASE("latency: jitter is bounded, keyed on the sequence number, never reorders") {
    LatencyConfig c;
    c.entry_us = 100;
    c.cancel_us = 50;
    c.jitter_us = 1000;
    c.seed = 3;
    Latency a(c), b(c);
    Ts prev = 0;
    bool varied = false;
    for (std::uint64_t seq = 1; seq <= 2000; ++seq) {
        const Ts j = a.jitter(seq);
        CHECK(j >= 0);
        CHECK(j <= 1000);
        CHECK(j == b.jitter(seq));  // reproducible
        if (j != a.jitter(1)) varied = true;
        const Ts t = static_cast<Ts>(seq) * 10;  // decisions 10 us apart, jitter up to 1 ms
        const Ts arr = a.arrival(t, seq, seq % 3 == 0);
        CHECK(arr >= prev);  // FIFO
        CHECK(arr >= t + 50);
        prev = arr;
    }
    CHECK(varied);
}

TEST_CASE("latency: jitter is keyed on the day; reset(day) restarts the FIFO clamp") {
    LatencyConfig c;
    c.jitter_us = 100000;
    Latency a(c), b(c);
    a.reset(20241201);
    b.reset(20241202);
    bool differs = false;
    for (std::uint64_t seq = 1; seq <= 50; ++seq) differs |= a.jitter(seq) != b.jitter(seq);
    CHECK(differs);
    const Ts first = a.arrival(1000, 1, false);
    (void)a.arrival(500000, 2, false);
    a.reset(20241201);
    CHECK(a.arrival(1000, 1, false) == first);
}
