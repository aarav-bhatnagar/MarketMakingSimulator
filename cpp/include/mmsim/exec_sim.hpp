#pragma once
// Queue-aware execution simulator (SPEC §5). Our orders live as real orders (owner =
// kOwnerSelf) in the L3 matching engine's FIFO queues next to the phantom exchange
// liquidity synthesised by L3Synth, so fills are queue-aware by construction.
//
// Rules implemented (audit ids from SPEC §5):
// * A1-B1 two clocks. submit()/cancel() are decided at local time t; the message
//   reaches the exchange at arrive = t + latency (Latency: FIFO, never reordered). An
//   order joins the engine (back of its level) before the first market event with
//   exch_ts >= arrive. A market event e may fill it only if
//   arrive <= e.exch_ts < cancel_arrive. Orders that are in the engine but not eligible
//   for a trade print are pulled out for that print and re-inserted at the same queue
//   position; ineligible orders that an opposite book update would cross are
//   re-queued (not yet arrived: post-only re-check at arrival) or finalised (cancel
//   arrived). A cancelled order stays in the engine for cancel_hold_us of local time
//   after its cancel arrived (so lagging trade prints with exch_ts < cancel_arrive can
//   still fill it), then is removed. Fill reports carry the filling event's local_ts.
//   Prints that would have reached an order already removed (hold expired, or cancel
//   arrived before activation) with arrive <= exch_ts < cancel_arrive are counted as
//   dropped prints (ring of the last 16 removed orders).
// * A1-S3 post-only. At arrival an order that would cross the opposite best is rejected
//   (counted, reported); it never trades as taker.
// * A1-B3 time-weighted split. For the first depth update at our level whose window
//   (E_prev, E] contains our arrival a, the fraction (a - E_prev)/(E - E_prev) of a size
//   increase goes AHEAD of us (all of it if E < a; none if a <= E_prev); `Pessimistic`
//   puts all of an in-window increase ahead. E_prev = exch_ts of the previous depth
//   batch (stream-wide). Fills of orders that received split volume are counted.
//   Every own order at the level gets its own placement (FIFO = id order): with
//   desired ahead a_k, cumulative c_k = max(a_1..a_k), c_k - c_{k-1} goes directly
//   ahead of order k (volume ahead of an earlier order is ahead of later ones too).
// * A1-S1 cancel-position models (L3Synth): Uniform (default), Front (optimistic),
//   Back (pessimistic). Draws keyed per market event (A1-S10).
// * A1-B2 reconciliation on exchange time. A trade with exch_ts <= last depth exch_ts
//   at its (maker side, price) is already reflected in the depth: no phantom volume is
//   consumed again (L3Synth::apply_trade with replay 0). Its effect on our queue
//   position is re-attributed to front-of-queue consumption: if the covering depth
//   update was a decrease recorded while our order rested there, the uniform cancel's
//   share that was ahead of us is replaced by front consumption (record path: the
//   earliest unconsumed record at the level with record exch_ts >= the trade's, then
//   the next, while trade volume remains; one record per decrease, 32 slots, a slot
//   is reusable once consumed, stale (> rec_horizon_us old) or its order left the
//   level; evicting a live record is counted as rec_overflow). If no record matches but the
//   level had a decrease with exch_ts >= the trade's (record lost), nothing is rotated
//   (reflected_no_record). Otherwise the trade consumes a virtual FIFO walk (phantom
//   ahead of us is rotated to the back, we fill once the volume ahead has traded). Callers feed every equal-
//   local_ts group trades first (for_each_trades_first).
// * A1-S2 crossing without a print. An opposite book update that reaches our resting
//   price fills us as maker for min(our qty, crossing level qty) at our price (L3Synth
//   uncross + phantom add trades against our order).
// * A1-S4 reconnect gaps (find_reconnect_gaps): inside a gap all our orders are
//   cancelled, no fills happen and submits are rejected; afterwards new orders join at
//   the back. Gap time and scoring minutes touched are reported.
// * Inventory hard limit: a submit whose worst case (position + all working orders on
//   that side + this order) would exceed q_max is rejected.
// * A1-S9 end of day: begin_liquidation(t) sends cancels for every order through the
//   normal cancel latency (orders stay fillable until their cancels arrive) and stops
//   new submits; the caller keeps feeding events, then liquidate() walks the replayed
//   phantom book for |q| as taker (taker fee per level). Volume beyond the levels
//   walked (shortfall) is priced liq_shortfall_penalty_bps worse than the last level.
//   Cost vs mid is reported (M5 books it into the last 1-min return).
//
// Hot path: fixed own-order table (kMaxOwn), reserved report/scratch vectors; no
// allocation per event in steady state, no exceptions, no virtual calls.
#include <array>
#include <cstdint>
#include <limits>
#include <span>
#include <vector>

#include "mmsim/fees.hpp"
#include "mmsim/l3_synth.hpp"
#include "mmsim/latency.hpp"
#include "mmsim/matching_engine.hpp"
#include "mmsim/portfolio.hpp"
#include "mmsim/types.hpp"

namespace mmsim {

enum class SplitModel : std::uint8_t { TimeWeighted = 0, Pessimistic };

inline constexpr Ts kNever = std::numeric_limits<Ts>::max();

struct ExecConfig {
    double tick_size = 1.0;
    double lot_size = 1.0;
    std::uint32_t day = 0;
    std::uint64_t seed = 1;
    CancelModel cancel_model = CancelModel::Uniform;
    SplitModel split_model = SplitModel::TimeWeighted;
    LatencyConfig latency{};
    FeeModel fees{};
    Qty q_max = std::numeric_limits<Qty>::max() / 4;  // |position| hard limit (lots)
    Ts cancel_hold_us = 50'000;  // local time a cancelled order stays fillable by lagging prints
    double liq_shortfall_penalty_bps = 50.0;  // EOD shortfall beyond the walked levels
    Ts rec_horizon_us = 1'000'000;  // A1-B2 records older than this (exch time) may be reused
    MatchingEngine::Config engine{};
    std::size_t series_reserve = 2048;
};

// A reconnect gap (A1-S4): events with begin_excl < local_ts <= end_incl.
struct GapRange {
    Ts begin_excl;  // local_ts of the last non-snapshot book row before the snapshot
    Ts end_incl;    // local_ts of the last row of the snapshot block
};
// Scans a day (file order) for mid-day snapshot blocks. The first snapshot block of the
// day (before any non-snapshot book row) is the initial book, not a gap.
void find_reconnect_gaps(std::span<const Event> ev, std::vector<GapRange>& out);

enum class ReportType : std::uint8_t { Fill = 0, Rejected, Cancelled };
enum class RejectReason : std::uint8_t { None = 0, PostOnly, InventoryLimit, Gap, TableFull, Invalid, UnknownId, Liquidating };
enum class FillSource : std::uint8_t { None = 0, Trade, Cross, Reflected, Liquidation };
[[nodiscard]] const char* to_string(RejectReason r) noexcept;
[[nodiscard]] const char* to_string(FillSource s) noexcept;

struct ExecReport {
    OrderId id;
    Ts local_ts;  // when the strategy learns it
    Ts exch_ts;
    Qty qty;        // fill qty (Fill) or 0
    Qty remaining;  // our order's qty left after this report
    double fee;
    Px px;
    Side side;
    ReportType type;
    RejectReason reason;
    FillSource source;
};

struct SubmitResult {
    OrderId id = 0;  // 0 if rejected
    RejectReason reason = RejectReason::None;
    Ts arrive_exch_ts = 0;
};

struct ExecStats {
    std::uint64_t submits = 0, accepted = 0, cancel_requests = 0;
    std::uint64_t rej_post_only = 0, rej_inventory = 0, rej_gap = 0, rej_full = 0, rej_invalid = 0;
    std::uint64_t activations = 0, cancels_done = 0, cancels_before_arrival = 0;
    std::uint64_t fills = 0;
    Qty fill_qty = 0, fill_qty_trade = 0, fill_qty_cross = 0, fill_qty_reflected = 0, fill_qty_split = 0;
    std::uint64_t pullouts = 0, cross_requeues = 0, cross_finalised = 0;
    std::uint64_t reflected_trades = 0, recon_records_used = 0, rec_overflow = 0, reflected_no_record = 0;
    std::uint64_t dropped_prints = 0;  // prints that reached an already-removed order (A1-B1)
    Qty dropped_print_qty = 0;
    Qty reflected_rotated_qty = 0;
    std::uint64_t splits = 0;
    Qty split_inc_qty = 0, split_ahead_qty = 0;
    std::uint64_t gaps = 0, gap_cancels = 0;
    Ts gap_us = 0;
    std::uint64_t gap_minutes = 0;
    std::uint64_t ineligible_fills = 0, engine_errors = 0;  // must stay 0
    Qty liq_qty = 0, liq_shortfall_qty = 0;
    double liq_cost = 0;     // quote currency vs mid, excluding fees (penalty included)
    double liq_penalty = 0;  // part of liq_cost from the shortfall penalty
    double liq_fees = 0;
};

class ExecSim {
public:
    static constexpr int kMaxOwn = 64;

    explicit ExecSim(const ExecConfig& cfg);
    ExecSim(const ExecSim&) = delete;
    ExecSim& operator=(const ExecSim&) = delete;

    // New day: clears engine, synth, orders, portfolio and stats. Gaps (local time) are
    // copied; pass an empty span for none.
    void reset_day(std::uint32_t day, std::span<const GapRange> gaps = {});

    // Strategy side (decided at local time t, after the last on_event with local_ts <= t).
    SubmitResult submit(Ts t, Side side, Px px, Qty qty);
    bool cancel(Ts t, OrderId id);
    void cancel_all(Ts t);

    // Market side: one event (callers feed equal-local_ts groups trades first). The
    // reports produced by this event are valid until the next call.
    void on_event(const Event& e);
    [[nodiscard]] std::span<const ExecReport> reports() const noexcept { return reports_; }

    // End of day (A1-S9). begin_liquidation(t): cancels every order through the cancel
    // latency and rejects further submits (Liquidating); keep feeding events until the
    // cancels have arrived. liquidate(t): removes what is left (calls
    // begin_liquidation(t) first if needed) and walks the phantom book for |position|.
    void begin_liquidation(Ts local_ts);
    void liquidate(Ts local_ts);
    [[nodiscard]] bool liquidating() const noexcept { return liquidating_; }

    // Exchange-only view (phantom liquidity; our orders excluded).
    [[nodiscard]] Px exch_best_bid() const;
    [[nodiscard]] Px exch_best_ask() const;

    [[nodiscard]] Qty working_qty(Side side) const noexcept;  // pending + resting (+ cancel in flight)
    [[nodiscard]] int live_orders() const noexcept { return n_live_; }
    [[nodiscard]] bool in_gap() const noexcept { return in_gap_; }
    [[nodiscard]] const Portfolio& portfolio() const noexcept { return pf_; }
    [[nodiscard]] Portfolio& portfolio() noexcept { return pf_; }
    [[nodiscard]] const ExecStats& stats() const noexcept { return st_; }
    [[nodiscard]] const L3SynthStats& synth_stats() const noexcept { return synth_.stats(); }
    [[nodiscard]] const MatchingEngine& engine() const noexcept { return eng_; }
    [[nodiscard]] const L3Synth<MatchingEngine>& synth() const noexcept { return synth_; }
    [[nodiscard]] const Latency& latency() const noexcept { return lat_; }
    [[nodiscard]] const ExecConfig& config() const noexcept { return cfg_; }
    // Engine own volume == our resting orders, order by order. Cheap (live orders only).
    [[nodiscard]] bool consistent() const;

private:
    enum class St : std::uint8_t { Free = 0, Pending, Active };
    struct Own {
        OrderId id = 0;
        Ts arrive = 0;
        Ts cancel_arrive = kNever;
        Qty qty = 0;
        Px px = 0;
        Side side = Side::Bid;
        St st = St::Free;
        bool split_done = false;
        bool split_dep = false;
    };
    struct Rec {  // depth decrease at a level where our order rested (A1-B2 record path)
        OrderId own = 0;
        Ts exch = 0;
        Qty a_before = 0, c_ahead = 0, d_rem = 0;
        Px px = 0;
        Side side = Side::Bid;
        bool valid = false;
    };
    struct Ghost {  // recently removed order (dropped-print accounting)
        Ts arrive = 0, cancel_arrive = 0;
        Px px = 0;
        Side side = Side::Bid;
        bool valid = false;
    };
    struct Pulled {
        int slot;
        OrderId anchor;
    };

    [[nodiscard]] static bool eligible(const Own& o, Ts exch) noexcept { return exch >= o.arrive && exch < o.cancel_arrive; }
    [[nodiscard]] int find_slot(OrderId id) const noexcept;
    int alloc_slot() noexcept;
    void free_slot(int s) noexcept;
    void report(const Own& o, ReportType t, RejectReason r, FillSource src, Qty qty, double fee);
    void enter_gap();
    void expire_zombies(Ts local);
    void activate(Ts exch);
    void on_trade(const Event& e);
    void on_book(const Event& e);
    void on_reflected(const Event& e, Side maker, Px p, Qty t);
    void own_engine_fill(const Fill& f);
    void own_manual_fill(int slot, Qty q, Px px, FillSource src);
    [[nodiscard]] Qty phantom_ahead(const Own& o) const;
    void recompute_bounds() noexcept;
    void add_ghost(const Own& o) noexcept;
    void count_dropped(Side maker, Px p, Ts T, Qty q) noexcept;

    ExecConfig cfg_;
    MatchingEngine eng_;
    L3Synth<MatchingEngine> synth_;
    Latency lat_;
    Portfolio pf_;
    ExecStats st_;
    std::array<Own, kMaxOwn> own_{};
    std::array<int, kMaxOwn> live_{};  // slots in insertion order
    int n_live_ = 0;
    std::array<Rec, 32> recs_{};
    std::array<Ghost, 16> ghosts_{};
    int ghost_next_ = 0;
    bool liquidating_ = false;
    std::vector<ExecReport> reports_;
    std::vector<GapRange> gaps_;
    std::size_t gap_i_ = 0;
    bool in_gap_ = false;
    OrderId next_own_id_ = 0;
    std::uint64_t msg_seq_ = 0;
    Ts min_pending_arrive_ = kNever;
    Ts min_zombie_deadline_ = kNever;
    Ts cur_local_ = 0, cur_exch_ = 0;
    Ts prev_batch_e_ = 0, cur_batch_e_ = 0;
    FillSource cur_source_ = FillSource::None;
};

}  // namespace mmsim
