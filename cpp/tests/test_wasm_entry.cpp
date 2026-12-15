// The browser entry point accepts the generated market only (SPEC §7.1).
#include <cstdint>
#include <string_view>
#include <vector>

#include <doctest/doctest.h>

#include "../wasm/mmsim_wasm.cpp"
#include "mmsim/event_reader.hpp"

TEST_CASE("wasm entry: only the SYNTHETIC symbol loads") {
    const auto load = [](const char* symbol) {
        const EvtHeader h = make_evt_header(20000101, symbol, 0.1, 0.001, 1);
        const std::uint32_t len[5] = {1, 1, 1, 1, 1};
        std::vector<std::uint8_t> b(kSliceMagic, kSliceMagic + 8);
        const auto add = [&](const void* p, std::size_t n) {
            const auto* q = static_cast<const std::uint8_t*>(p);
            b.insert(b.end(), q, q + n);
        };
        add(&h, sizeof h);
        add(len, sizeof len);
        for (const int v : {20, 4, 6, 3, 0b1011}) b.push_back(static_cast<std::uint8_t>(v));
        return mm_load_slice(b.data(), b.size());
    };
    CHECK(load("SYNTHETIC") == 0);
    CHECK(mm_size(3) == sizeof(Event));
    for (const char* s : {"BTCUSDT", "ETHUSDT", "SYNTHETIC2", "SYNTH", ""}) {
        CHECK(load(s) == 1);
        CHECK(std::string_view(mm_error()).find("SYNTHETIC") != std::string_view::npos);
        CHECK(mm_size(3) == 0);
    }
}
