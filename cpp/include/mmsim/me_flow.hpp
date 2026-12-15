#pragma once
// Synthetic random order flow for the matching engines (differential tests, mebench,
// Google Benchmark). Deterministic for a given config (own PRNG).
//
// Passive limit adds around a random-walk mid (geometric distance from the touch),
// aggressive limits that cross the opposite side, market and IOC orders, cancels and
// modifies (priority-keeping reductions and priority-losing reprices / increases) of
// previously issued IDs (some of them already filled -> UnknownId), optional invalid
// operations (zero/negative qty, bad price, duplicate ID, unknown ID), far-from-mid
// orders and mid jumps that exercise the far store and recentering, and a share of
// orders flagged as "ours" (owner = 1).

#include <cstddef>
#include <cstdint>
#include <vector>

#include "mmsim/matching_engine.hpp"

namespace mmsim {

struct FlowConfig {
    std::uint64_t seed = 1;
    std::size_t n_ops = 1'000'000;
    Px start_px = 1'000'000;
    // Op mix (normalised internally).
    double w_add = 0.48;
    double w_cancel = 0.34;
    double w_modify = 0.10;
    double w_market = 0.03;
    double w_ioc = 0.05;
    double p_cross = 0.05;          // share of adds priced through the opposite side
    double mean_offset = 8.0;       // mean distance (ticks) of passive adds from mid
    double p_mid_step = 0.05;       // probability per op that mid moves by +-1 tick
    double p_far = 0.0;             // share of adds placed far from mid
    int far_offset = 200'000;       // max distance of far adds from mid
    double p_jump = 0.0;            // probability per op of a mid jump of jump_ticks
    int jump_ticks = 30'000;
    double p_invalid = 0.0;         // probability per op of an invalid / unknown-id op
    double p_own = 0.1;             // share of adds flagged owner = 1
    std::size_t target_live = 20'000;  // tracked-ID count around which cancels are biased up
};

[[nodiscard]] std::vector<MeOp> make_flow(const FlowConfig& cfg);

}  // namespace mmsim
