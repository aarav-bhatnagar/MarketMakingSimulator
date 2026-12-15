#pragma once
// Order-entry / cancel latency and model-inference latency (SPEC §4, §5 A1-B1, A1-S10).
//
// * Entry latency: arrive_exch_ts = decide_local_ts + entry_us + jitter, where jitter is
//   uniform on [0, jitter_us], drawn from a counter-based hash keyed on (seed, day, our
//   message sequence number; the sequence restarts every day, so a day's draws never
//   depend on the days replayed before it) with our own integer mapping (no std:: distributions,
//   which are implementation-defined). Our own messages are never reordered: an arrival
//   is clamped to be >= the previous one (FIFO, like a single TCP session).
// * Cancels use the same path (cancel_us, same jitter stream, same FIFO clamp).
// * Model latency: a signal stamped ts becomes visible at ts + model_us (default 1 ms).
// * Feed latency is not modelled here: it is in the data (local_ts - exch_ts).
#include <cstdint>

#include "mmsim/l3_synth.hpp"  // mix64, uniform_below
#include "mmsim/types.hpp"

namespace mmsim {

struct LatencyConfig {
    Ts entry_us = 5000;   // new-order latency, local decision -> exchange arrival
    Ts cancel_us = 5000;  // cancel latency
    Ts jitter_us = 0;     // extra uniform jitter in [0, jitter_us]
    Ts model_us = 1000;   // model-inference latency (signal visibility)
    std::uint64_t seed = 1;
};

class Latency {
public:
    explicit Latency(const LatencyConfig& cfg = {}) noexcept : cfg_(cfg) {}

    // Exchange arrival time of our message number seq (new order or cancel) decided at
    // local time t. Monotone in call order (never reorders our own messages).
    [[nodiscard]] Ts arrival(Ts t, std::uint64_t seq, bool is_cancel) noexcept {
        Ts a = t + (is_cancel ? cfg_.cancel_us : cfg_.entry_us) + jitter(seq);
        if (a < last_) a = last_;
        last_ = a;
        return a;
    }
    // Jitter of message seq: uniform integer in [0, jitter_us] (keyed, reproducible).
    [[nodiscard]] Ts jitter(std::uint64_t seq) const noexcept {
        if (cfg_.jitter_us <= 0) return 0;
        const std::uint64_t h = mix64(mix64(mix64(cfg_.seed ^ 0x4A177E5ull) ^ day_) ^ seq);
        return static_cast<Ts>(uniform_below(h, static_cast<std::uint64_t>(cfg_.jitter_us) + 1));
    }
    // First local time at which a signal stamped ts may be used.
    [[nodiscard]] Ts signal_visible(Ts ts) const noexcept { return ts + cfg_.model_us; }

    // New day: clears the FIFO clamp and sets the day key of the jitter draws.
    void reset(std::uint32_t day = 0) noexcept {
        last_ = 0;
        day_ = day;
    }
    [[nodiscard]] const LatencyConfig& config() const noexcept { return cfg_; }

private:
    LatencyConfig cfg_;
    Ts last_ = 0;
    std::uint32_t day_ = 0;
};

}  // namespace mmsim
