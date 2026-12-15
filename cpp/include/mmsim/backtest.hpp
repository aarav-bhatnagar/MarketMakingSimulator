#pragma once
// One simulated day of the Avellaneda-Stoikov quoter through ExecSim (SPEC §5, §6): the
// event loop shared by the native app (cpp/apps/mmsim.cpp) and the browser build
// (cpp/wasm/mmsim_wasm.cpp), so the two cannot drift apart. Standard C++ only.
//
// Timeline of a day: decisions, sigma samples and touch samples happen on a local-time
// grid T = k * step_us, each with the state after every event with local_ts <= T
// (orders decided at T reach the exchange at T + latency). The first warmup_us
// (end rounded up to a whole UTC minute) fit k from market prints and the A1-N4 order
// size from the median touch; quoting and the 1-min mark-to-mid series start flat at the
// warm-up end. Quoting stops 1 s before the last event (begin_liquidation), then
// liquidate() exits the position (A1-S9), booked in the last series sample.
// Series samples fall on multiples of pnl_us (whole minutes) after the start sample. If
// the tail after the last one is shorter than pnl_us - 1 s it is merged into the previous
// interval, so the exit cost is always inside a full-length return.
//
// Messages: at each decision the cancels of both sides are sent before any submit. All
// our messages share one FIFO (latency.hpp), so a slow submit on one side would otherwise
// delay the other side's cancel.
//
// Signal (AS + ML, SPEC §3.2 and §6): an optional SigStream supplies s_hat, the predicted
// forward mid log-return. At grid time T only records with ts + model latency <= T are
// consumed, and the value is used only while fresh(T, 100 ms + model latency); otherwise
// the quoter falls back to plain AS for that decision.
//
// Fill-quality gate (AsConfig::gate): needs a version 3 stream, under the same visibility and
// freshness rules. The target quotes are computed first, then a side whose predicted net result
// at its target price is too low is withdrawn. Without a fresh prediction: plain AS.
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <vector>

#include "mmsim/event_source.hpp"
#include "mmsim/exec_sim.hpp"
#include "mmsim/sig_stream.hpp"
#include "mmsim/strategy_as.hpp"
#include "mmsim/types.hpp"

namespace mmsim {

inline constexpr Ts kMinuteUs = 60'000'000;

// Quote settings in basis points (SPEC §6), so that one value means the same on every day.
// A setting given here replaces its tick field in AsConfig. The conversion happens once, with
// the mid at the end of the warm-up, before the first quote:
//   ticks_per_bp = mid_ticks * 1e-4,  gamma = gamma_bp / ticks_per_bp,
//   requote_ticks = max(1, requote_bps * ticks_per_bp),  extra = extra_bps * ticks_per_bp.
// The results are not rounded: they are doubles in the quote math, and only the quote prices
// are rounded to ticks. With a requote threshold below 1 tick every move would requote, which
// is what 1 tick does, so 1 is the minimum.
struct BpConfig {
    std::optional<double> gamma, requote;  // 1/(bp * q_unit) and bp
    bool extra = false;                    // the `extra` argument of run_day is in bp
};

struct DayConfig {
    Ts warmup_us = 30 * kMinuteUs, step_us = 100'000, pnl_us = kMinuteUs, adverse_us = 1'000'000;
    ExecConfig exec;  // tick, lot, day are taken from the .evt header
    AsConfig as;
    BpConfig bp;
    // Tests only (no app sets it): added to the final equity, in quote currency, to prove
    // that the decomposition check can fail.
    double test_equity_fault = 0.0;
};

struct FillRow {
    Ts local_ts, exch_ts;
    OrderId id;
    Px px;
    Qty qty;
    double fee;
    double mid;        // exchange mid (ticks) just before the filling event (last valid one if the book is invalid)
    double mid_after;  // mid at the first grid time >= local_ts + adverse horizon
    Qty pos_after;
    Side side;
    FillSource src;
};

struct DayResult {
    std::uint64_t events = 0;  // events replayed; fewer than the scan counted = the source failed
    KFit kfit;
    double mid_start = 0;
    // The quote settings in use, in ticks. Those given in bp are NaN until quoting starts.
    double gamma_ticks = std::numeric_limits<double>::quiet_NaN(), requote_ticks = gamma_ticks,
           extra_ticks = gamma_ticks;
    double k_used = 0, median_touch = 0, var_at_start = 0, var_sum = 0;
    std::uint64_t var_n = 0;
    Qty size = 0, q_max = 0;
    bool started = false;
    Ts start_ts = 0, end_ts = 0;
    double eq_start = 0, eq_pre_eod = 0, eq_final = 0;
    Qty pos_pre_eod = 0;
    std::uint64_t maker_fills = 0, decisions = 0, guard_blocks = 0, quotes_placed = 0, side_off_minutes = 0;
    Qty maker_qty = 0;
    double spread_capture = 0, adverse = 0, maker_fees = 0, liq_cost = 0, liq_fees = 0;
    // Sum of position * mid change over every grid step and fill, accumulated during the
    // run (not a residual). decomp_error = spread_capture + inventory_pnl - maker_fees
    // - liq_cost - liq_fees - (eq_final - eq_start), all in quote currency.
    double inventory_pnl = 0, decomp_error = 0;
    ExecStats st;
    L3SynthStats ss;
    Portfolio pf{1.0, 1.0, 0};
    bool ledger_ok = false, engine_ok = false, qmax_ok = false, decomp_ok = false;
    std::uint64_t signal_decisions = 0;  // decisions taken with a fresh signal value
    FillGateStats gate;
};

// One row per decision-grid step from the start of quoting (display only: recording never
// feeds back into the simulation).
struct TraceRow {
    Ts ts;
    double mid;     // exchange mid (ticks); last valid one when the book is invalid
    double equity;  // quote currency, marked to mid, relative to the start of quoting
    Qty position;
    Px bid, ask;    // our working quotes after the decision; kNoBid / kNoAsk when none
};

// Runs one day (or slice). src is rewound first and holds exactly the events that `scan`
// describes. extra = half-spread widening (ticks, or bp if rc.bp.extra); flat = no trading;
// sig may be null (plain AS) and is rewound first. fills is overwritten; trace, if given, is
// overwritten with the grid rows.
DayResult run_day(const DayConfig& rc, const EvtHeader& hdr, EventSource& src, const DayScan& scan, double extra,
                  bool flat, SigStream* sig, std::vector<FillRow>& fills, std::vector<TraceRow>* trace = nullptr);

// The same for a day held in memory.
DayResult run_day(const DayConfig& rc, const EvtHeader& hdr, std::span<const Event> ev, std::span<const GapRange> gaps,
                  double extra, bool flat, SigStream* sig, std::vector<FillRow>& fills,
                  std::vector<TraceRow>* trace = nullptr);

}  // namespace mmsim
