#include <doctest/doctest.h>

#include <unordered_map>
#include <vector>

#include "mmsim/id_map.hpp"
#include "mmsim/order_pool.hpp"
#include "mmsim/synth.hpp"

using namespace mmsim;

TEST_CASE("id_map basics") {
    IdMap m(16);
    CHECK(m.size() == 0);
    CHECK(m.capacity() == 32);
    CHECK(m.find(5) == IdMap::kEmpty);
    CHECK(m.insert(5, 50) == IdMap::Insert::Inserted);
    CHECK(m.insert(5, 51) == IdMap::Insert::Exists);
    CHECK(m.find(5) == 50);
    CHECK(m.assign(5, 52));
    CHECK(m.find(5) == 52);
    CHECK_FALSE(m.assign(6, 1));
    CHECK(m.insert(0, 1) == IdMap::Insert::Inserted);  // key 0 is a valid key
    CHECK(m.insert(~0ull, 2) == IdMap::Insert::Inserted);
    CHECK(m.find(0) == 1);
    CHECK(m.find(~0ull) == 2);
    CHECK(m.erase(5));
    CHECK_FALSE(m.erase(5));
    CHECK(m.find(5) == IdMap::kEmpty);
    CHECK(m.size() == 2);
    m.clear();
    CHECK(m.size() == 0);
    CHECK(m.find(0) == IdMap::kEmpty);
}

TEST_CASE("id_map refuses beyond max_entries and can grow") {
    IdMap m(8);
    for (std::uint64_t k = 0; k < 8; ++k) CHECK(m.insert(k * 1000, static_cast<std::uint32_t>(k)) == IdMap::Insert::Inserted);
    CHECK(m.insert(99, 1) == IdMap::Insert::Full);
    CHECK(m.insert(0, 1) == IdMap::Insert::Exists);
    m.grow();
    CHECK(m.max_entries() == 16);
    CHECK(m.insert(99, 9) == IdMap::Insert::Inserted);
    for (std::uint64_t k = 0; k < 8; ++k) CHECK(m.find(k * 1000) == k);
}

TEST_CASE("id_map stress vs std::unordered_map (backward-shift delete)") {
    // Colliding key patterns (multiples of a power of two, sequential runs) and heavy
    // insert/erase churn at full design load.
    for (std::uint64_t seed : {1ull, 2ull, 3ull}) {
        const std::size_t kMax = 4096;
        IdMap m(kMax);
        std::unordered_map<std::uint64_t, std::uint32_t> ref;
        Rng rng(seed);
        std::vector<std::uint64_t> keys;
        auto make_key = [&]() -> std::uint64_t {
            switch (rng.below(3)) {
                case 0: return rng.next();
                case 1: return rng.below(20000) << 32;   // same low bits
                default: return 1'000'000 + rng.below(20000);  // dense sequential range
            }
        };
        for (int it = 0; it < 200'000; ++it) {
            const std::uint64_t r = rng.below(10);
            if (r < 5) {
                const std::uint64_t k = make_key();
                const std::uint32_t v = static_cast<std::uint32_t>(rng.below(1u << 30));
                const auto res = m.insert(k, v);
                if (ref.count(k)) {
                    REQUIRE(res == IdMap::Insert::Exists);
                } else if (ref.size() >= kMax) {
                    REQUIRE(res == IdMap::Insert::Full);
                } else {
                    REQUIRE(res == IdMap::Insert::Inserted);
                    ref[k] = v;
                    keys.push_back(k);
                }
            } else if (r < 9 && !keys.empty()) {
                const std::size_t i = rng.below(keys.size());
                const std::uint64_t k = keys[i];
                const bool present = ref.erase(k) > 0;
                REQUIRE(m.erase(k) == present);
                keys[i] = keys.back();
                keys.pop_back();
            } else {
                const std::uint64_t k = keys.empty() || rng.chance(0.3) ? make_key() : keys[rng.below(keys.size())];
                auto it2 = ref.find(k);
                REQUIRE(m.find(k) == (it2 == ref.end() ? IdMap::kEmpty : it2->second));
            }
            REQUIRE(m.size() == ref.size());
        }
        for (const auto& [k, v] : ref) REQUIRE(m.find(k) == v);
        // backward shift keeps probe runs short (no tombstone build-up)
        CHECK(m.max_probe() < 64);
    }
}

namespace {
struct PNode {
    std::uint64_t payload;
    std::uint32_t next;
};
}  // namespace

TEST_CASE("order_pool alloc/release and exhaustion") {
    OrderPool<PNode> p(3);
    CHECK(p.capacity() == 3);
    const std::uint32_t a = p.alloc(), b = p.alloc(), c = p.alloc();
    CHECK(a == 0);
    CHECK(b == 1);
    CHECK(c == 2);
    CHECK(p.full());
    CHECK(p.alloc() == kNil);
    CHECK(p.live() == 3);
    p.release(b);
    CHECK_FALSE(p.full());
    CHECK(p.alloc() == b);  // LIFO reuse
    p.release(a);
    p.release(c);
    CHECK(p.live() == 1);
    p.reset();
    CHECK(p.live() == 0);
    CHECK(p.alloc() == 0);
}
