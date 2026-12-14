#pragma once
// Synthetic .evt event generator (tests, mkevt, bench/validate without real data).
// A random-walk L2 book: an opening snapshot, batches of level updates and deletes
// around a drifting mid, trade prints, occasional reconnect snapshots (which drop
// some levels, so a missing reset is detectable), occasional deletes of levels that
// do not exist, far-from-mid levels and rare large jumps that force recentering.
// Deterministic for a given config (own PRNG, no <random> distributions).

#include <cstdint>
#include <vector>

#include "mmsim/types.hpp"

namespace mmsim {

struct SynthConfig {
    std::uint64_t seed = 1;
    std::size_t n_events = 1'000'000;  // generation stops after the batch that reaches this
    Px start_px = 1'000'000;           // ticks
    Ts start_ts_us = 1'733'011'200'000'000;  // 2024-12-01T00:00:00Z
    int snapshot_depth = 500;          // levels per side in a snapshot
    double p_trade_batch = 0.15;       // probability a batch is a trade batch
    double p_reconnect = 2e-5;         // probability per batch of a reconnect snapshot
    double p_jump = 1e-5;              // probability per batch of a large mid jump
    int jump_ticks = 40'000;           // size of a large jump (> default window)
    double p_far = 0.01;               // probability an update targets a far level
    int far_offset = 60'000;           // max offset of far levels from mid
    double p_delete_missing = 0.002;   // probability an update deletes a non-existent level
    double mean_offset = 25.0;         // mean distance (ticks) of near updates from mid
};

[[nodiscard]] std::vector<Event> make_synthetic_events(const SynthConfig& cfg);

// Small deterministic PRNG (splitmix64-seeded xorshift-style), shared by tests.
class Rng {
public:
    explicit Rng(std::uint64_t seed) noexcept : s_(seed ? seed : 0x9E3779B97F4A7C15ull) {}
    std::uint64_t next() noexcept {
        std::uint64_t z = (s_ += 0x9E3779B97F4A7C15ull);
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
        return z ^ (z >> 31);
    }
    // Uniform integer in [0, n), n > 0.
    std::uint64_t below(std::uint64_t n) noexcept { return next() % n; }
    // Uniform integer in [lo, hi].
    std::int64_t range(std::int64_t lo, std::int64_t hi) noexcept {
        return lo + static_cast<std::int64_t>(below(static_cast<std::uint64_t>(hi - lo) + 1));
    }
    double uniform() noexcept { return static_cast<double>(next() >> 11) * 0x1.0p-53; }
    bool chance(double p) noexcept { return uniform() < p; }

private:
    std::uint64_t s_;
};

}  // namespace mmsim
