#pragma once
// Randomized differential testing: optimised MatchingEngine vs v0 RefMatchingEngine.
// Every op's ExecResult and fill sequence must be identical; the full book state
// (best prices, per-level qty/own qty/count, every order of every level in FIFO order)
// is compared every `check_every` ops and at the end.

#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "mmsim/matching_engine.hpp"

namespace mmsim {

struct DiffResult {
    std::uint64_t ops = 0;
    std::uint64_t fills = 0;
    std::uint64_t rejects = 0;
    std::uint64_t state_checks = 0;
    std::uint64_t divergences = 0;
    std::uint64_t recenters = 0;   // optimised engine
    std::uint64_t far_levels = 0;  // optimised engine
    std::size_t max_live = 0;
    std::string first_error;  // empty when divergences == 0
};

// Full-state comparison. On mismatch returns false and describes it in *why.
bool same_engine_state(const MatchingEngine& a, const RefMatchingEngine& b, std::string* why);

// Runs ops through fresh engines (stops at the first divergence).
DiffResult run_differential(std::span<const MeOp> ops, const MatchingEngine::Config& cfg,
                            std::uint64_t check_every);

}  // namespace mmsim
