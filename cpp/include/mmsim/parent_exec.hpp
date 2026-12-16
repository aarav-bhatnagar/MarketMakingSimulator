#pragma once
// Execution mode (SPEC §5.1): trades that must be made anyway. Parent orders arrive on a fixed
// schedule, each a small fixed notional with a hard deadline. A policy may rest the order at
// the touch, move it, cancel it, or cross the spread. Resting orders go through ExecSim
// unchanged (queue, latency, cancel models, maker fee); nothing in ExecSim knows about parents.
//
// * Decisions are made on the local-time grid k * step + model latency, so that a forecast
//   stamped k * step is used at the first moment it is visible. All policies share the grid.
//   Once a cancel is confirmed, the policy decides again at the end of that event's group.
// * No double execution. A new order, or a crossing, is only sent for what is left once the
//   previous order is known to be gone:
//   - moving an order: cancel, wait for ExecSim's Cancelled report (cancel arrival plus
//     cancel_hold_us, when late prints can no longer fill it), then submit the remainder;
//   - crossing with an order out: the cancel arrives at C, its confirmation is back at
//     C + ack_us, and the market order reaches the exchange entry_us later. Its levels are read
//     from the book at that time; its quantity is fixed when ExecSim closes the old order,
//     because the confirmation of a live exchange already counts every earlier fill.
// * Crossing walks the replayed book (phantom liquidity) at the arrival of the market order,
//   level by level, taker fee on each. `After` waits for the first depth message that covers
//   the arrival instead of using the last one before it. The walk does not remove liquidity.
// * The last decision is taken early enough for the crossing to arrive by the deadline.
// * Reconnect gaps: ExecSim cancels the order, nothing crosses inside the gap, and the parent
//   goes on afterwards. Parents that would arrive in a gap are not started (row with qty 0).
//
// Jitter must be 0: the confirmation time of a cancel is computed, not drawn.
#include <cstdint>
#include <vector>

#include "mmsim/event_source.hpp"
#include "mmsim/exec_sim.hpp"
#include "mmsim/sig_stream.hpp"
#include "mmsim/types.hpp"

namespace mmsim {

enum class ParentSignal : std::uint8_t { None = 0, Imbalance, Forecast };
enum class CrossBook : std::uint8_t { Before = 0, After };
enum class CrossReason : std::uint8_t { None = 0, Arrival, Deadline, GiveUp, Signal, Stop };
[[nodiscard]] const char* to_string(CrossReason r) noexcept;

struct ParentPolicy {
    bool cross_at_once = false;
    double repeg_bps = 0.0;  // move the order once the touch is further than this from it (0: any move)
    Ts give_up_us = 0;       // cross after this time (0: only at the deadline)
    double stop_bps = 0.0;   // cross once the mid has moved this much against the order (0: off)
    ParentSignal signal = ParentSignal::None;
    // Both are compared with x = signal * side: positive = the price is expected to move against us.
    double cross_at = 0.0;  // cross when x >= cross_at (0: off)
    double wait_at = 0.0;   // when x <= -wait_at: no order in the book, no crossing before the deadline (0: off)
};

struct ParentConfig {
    ExecConfig exec;  // tick, lot and day are taken from the .evt header; jitter_us must be 0
    ParentPolicy policy;
    Ts warmup_us = 1'800'000'000, step_us = 100'000;
    Ts interval_us = 40'000'000, deadline_us = 30'000'000;
    Ts ack_us = 5000;  // exchange -> us, confirmation of a cancel
    double notional = 1000.0;
    std::uint64_t side_seed = 1;
    bool alternate = false;  // sides: alternating, else a seeded coin per parent
    CrossBook cross_book = CrossBook::Before;
};

struct ParentRow {
    std::uint32_t idx = 0;
    Side side = Side::Bid;  // Bid = buy
    Ts arrival_ts = 0, done_ts = 0;  // done: exchange time of the last execution
    double mid = 0;                  // at arrival, ticks
    Qty qty = 0, maker_qty = 0, taker_qty = 0, shortfall_qty = 0;
    std::int64_t cash = 0;  // sum of price * qty, ticks * lots
    double fees = 0;        // quote currency
    double cost_bps = 0;    // against the arrival mid, fees included; NaN unless complete
    std::uint32_t orders = 0, cancels = 0, rejects = 0;
    CrossReason reason = CrossReason::None;
    Ts cross_decided_ts = 0;
    Ts cross_signal_ts = 0;  // feature time of the forecast behind a Signal crossing
    bool complete = false, in_time = false, gap = false;
    [[nodiscard]] double avg_px() const noexcept {
        const Qty q = maker_qty + taker_qty;
        return q > 0 ? static_cast<double>(cash) / static_cast<double>(q) : 0.0;
    }
};

struct ParentResult {
    std::uint64_t events = 0;
    std::uint64_t decisions = 0, signal_decisions = 0;
    std::uint64_t early_signals = 0;  // decisions with a value not yet visible: must stay 0
    std::uint64_t orphan_reports = 0, double_executions = 0;  // must stay 0
    std::uint64_t not_started = 0, incomplete = 0;
    double mean_touch = 0;  // mean of the two touch sizes at the arrivals, lots
    double cash_error = 0;  // quote currency: rows against the portfolio, fees included
    bool ledger_ok = false, engine_ok = false, signal_ok = false;
    ExecStats st;
};

// Runs every parent of the day in one pass. rows is overwritten. sig is needed for Forecast.
ParentResult run_parents(const ParentConfig& pc, const EvtHeader& hdr, EventSource& src, const DayScan& scan,
                         SigStream* sig, std::vector<ParentRow>& rows);

}  // namespace mmsim
