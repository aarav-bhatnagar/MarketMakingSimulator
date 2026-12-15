#pragma once
// L2 -> L3 phantom-flow synthesis (SPEC §5, "Queue position by L3 reconstruction").
//
// Drives a matching engine (any MatchingEngineApi) from replayed .evt events:
//
// * Book update (side, p, X), with phantom volume V = level qty - own qty at p:
//     X > V : add one phantom order of X - V at the back of the FIFO (behind ours);
//     X < V : remove V - X from phantom orders by the cancel-position model:
//               Uniform  volume-weighted random (seeded): repeatedly pick a phantom lot
//                        uniformly, cancel min(that order's qty, still-to-cancel) from
//                        its order. Exactly pro-rata in expectation while the amount
//                        left to cancel is <= the picked order; ~pro-rata otherwise.
//               Front    oldest phantom orders first: cancels come from the front of
//                        the queue (OPTIMISTIC for us; labels per audit A1-S1)
//               Back     newest phantom orders first: cancels come from behind us
//                        (PESSIMISTIC for us)
//             Uniform draws are counter-based (A1-S10): every draw is
//             keyed_hash(seed, day, side, px, event_index, k) mapped to [0, n) by a
//             128-bit multiply-high (no std:: distributions), so two strategy arms that
//             replay the same events see identical draws regardless of their own orders.
//             Partial removals are priority-keeping modifies, full ones are cancels.
//             Our own orders (owner != 0) are never touched.
//   Placement (A1-B3): apply_book(e, placement) can put `ahead_qty` of an increase
//   directly AHEAD of one of our orders (engine add_before) and the rest at the back.
//   The time-weighted split itself is computed by the M4 exec sim.
// * Before a phantom add that would cross the opposite side (stale levels during a
//   price move inside one batch, or stream-ordering artefacts), opposite phantom levels
//   at crossing prices are purged (counted: uncross_levels / uncross_qty). Phantom
//   liquidity never trades against phantom liquidity.
// * Snapshot block (Tardis rule, as OrderBook: a snapshot row after a non-snapshot book
//   row starts a block): rows are applied with the same X-vs-V rule (so the queue
//   position of our orders is preserved as far as possible); when the block ends (next
//   non-snapshot book row, or finish()), every level that still holds phantom volume but
//   was not in the snapshot is cleared.
// * Trade print (p, qty, aggressor a): replayed as an IOC order of the printed qty,
//   limit p, side a, against side not-a. It consumes FIFO through phantom and own orders
//   (and through any better-priced levels first: trade_through_qty).
// * Reconciliation: fills reduce V immediately; the next L2 update at that level sets
//   V := X with the same rule, so a trade that the L2 stream later reports as a size
//   decrease is not double counted (X == V -> no op: recon_exact).
//
// Diagnostics (cheap, always on): per-level last L2 size X and synth-side V, phantom-vs-
// L2 drift sum |V - X| maintained incrementally and sampled at every batch end, split
// into "explained" (the level has fills or uncross purges since its last L2 update) and
// "unexplained" (must be 0); the stream-ordering heuristic (a size decrease at the maker
// level whose exchange timestamp is >= the trade's reached us before the trade); and the
// classification of the first L2 update after a trade.
//
// Optionally records every engine op it issues (MeOp) so the identical L3 flow can be
// replayed against other engines (mebench, differential checks on real data).
// Phantom order IDs start at phantom_id_base; IOC taker IDs at taker_id_base.
// Event order: on_event processes events as given. for_each_trades_first() lets a caller
// process every equal-local_ts group's trades before its book rows (SPEC §5 A1-B2).

#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

#include "mmsim/event_source.hpp"
#include "mmsim/level_index.hpp"
#include "mmsim/matching_engine.hpp"
#include "mmsim/types.hpp"

namespace mmsim {

enum class CancelModel : std::uint8_t { Uniform = 0, Back, Front };
[[nodiscard]] const char* to_string(CancelModel m) noexcept;
bool parse_cancel_model(std::string_view s, CancelModel& out) noexcept;

// splitmix64 finaliser.
[[nodiscard]] constexpr std::uint64_t mix64(std::uint64_t z) noexcept {
    z += 0x9E3779B97F4A7C15ull;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}
// Counter-based draw keyed on a market event (A1-S10). day_key is the part that stays
// constant over a day.
[[nodiscard]] constexpr std::uint64_t day_key(std::uint64_t seed, std::uint32_t day) noexcept {
    return mix64(seed ^ mix64(day));
}
[[nodiscard]] constexpr std::uint64_t keyed_hash(std::uint64_t key, Side side, Px px, std::uint64_t event_index,
                                                 std::uint32_t k) noexcept {
    std::uint64_t h = mix64(key ^ ((static_cast<std::uint64_t>(side) << 32) | static_cast<std::uint32_t>(px)));
    h = mix64(h ^ event_index);
    return mix64(h ^ k);
}
[[nodiscard]] constexpr std::uint64_t keyed_hash(std::uint64_t seed, std::uint32_t day, Side side, Px px,
                                                 std::uint64_t event_index, std::uint32_t k) noexcept {
    return keyed_hash(day_key(seed, day), side, px, event_index, k);
}
// Uniform integer in [0, n) from a 64-bit hash: floor(h * n / 2^64) (portable mulhi).
[[nodiscard]] constexpr std::uint64_t uniform_below(std::uint64_t h, std::uint64_t n) noexcept {
    const std::uint64_t hl = h & 0xFFFFFFFFu, hh = h >> 32, nl = n & 0xFFFFFFFFu, nh = n >> 32;
    const std::uint64_t ll = hl * nl, lh = hl * nh, hl2 = hh * nl, hh2 = hh * nh;
    const std::uint64_t mid = (ll >> 32) + (lh & 0xFFFFFFFFu) + (hl2 & 0xFFFFFFFFu);
    return hh2 + (lh >> 32) + (hl2 >> 32) + (mid >> 32);
}

// Where part of an L2 increase goes (A1-B3). ahead_qty (clamped to the increase) is
// inserted directly ahead of our resting order ahead_of; the rest goes to the back.
struct Placement {
    OrderId ahead_of = 0;
    Qty ahead_qty = 0;
};

struct L3SynthConfig {
    CancelModel cancel_model = CancelModel::Uniform;
    std::uint64_t seed = 1;
    std::uint32_t day = 0;  // YYYYMMDD, part of the cancel-draw key
    OrderId phantom_id_base = OrderId{1} << 62;
    OrderId taker_id_base = (OrderId{1} << 62) | (OrderId{1} << 61);
    std::size_t level_reserve = std::size_t{1} << 16;  // initial per-level state capacity
};

struct L3SynthStats {
    // input
    std::uint64_t book_events = 0, trade_events = 0, invalid_events = 0;
    std::uint64_t snapshot_blocks = 0, snapshot_rows = 0, batch_ends = 0;
    // phantom flow issued
    std::uint64_t phantom_adds = 0, phantom_adds_ahead = 0, cancels_full = 0, cancels_partial = 0, uniform_picks = 0;
    Qty add_qty = 0, cancel_qty = 0;
    // trade replay
    std::uint64_t trades_unfilled = 0;
    Qty trade_qty = 0, trade_filled_qty = 0, trade_unfilled_qty = 0, trade_through_qty = 0, trade_own_qty = 0;
    // uncross purges and snapshot rebuild
    std::uint64_t uncross_levels = 0, snapshot_levels_cleared = 0;
    Qty uncross_qty = 0, snapshot_qty_cleared = 0;
    // first L2 update at a level after fills there
    std::uint64_t recon_exact = 0, recon_readd = 0, recon_extra_cancel = 0;
    Qty recon_readd_qty = 0, recon_extra_cancel_qty = 0;
    // stream ordering: decrease at the maker level arrived before the trade (heuristic)
    std::uint64_t trades_at_known_level = 0, dec_before_trade = 0;
    Qty dec_before_trade_qty = 0;
    // drift sampled at batch ends
    std::uint64_t batch_ends_drift = 0, batch_ends_unexplained = 0;
    Qty max_drift_qty = 0, max_unexplained_qty = 0;
    std::uint64_t max_drift_levels = 0;
    double sum_drift_qty = 0;
    // consistency
    std::uint64_t engine_errors = 0, v_mismatch = 0;
    std::size_t max_live_orders = 0;
    // exec-sim hooks (M4): trades replayed partly/not at all because the depth stream
    // already reflected them (A1-B2), and phantom volume rotated front -> back
    std::uint64_t trades_reflected = 0;
    Qty reflected_qty = 0, rotated_qty = 0;
};

template <MatchingEngineApi Engine>
class L3Synth {
public:
    explicit L3Synth(Engine& eng, const L3SynthConfig& cfg = {})
        : eng_(eng), cfg_(cfg), next_id_(cfg.phantom_id_base), next_taker_(cfg.taker_id_base),
          day_key_(day_key(cfg.seed, cfg.day)) {
        levels_.reserve(cfg.level_reserve);
        scratch_.reserve(1024);
    }

    void set_recorder(std::vector<MeOp>* rec) noexcept { rec_ = rec; }

    // Clears the engine and all synth state (new day). Stats are reset too.
    void reset() {
        eng_.clear();
        levels_.clear();
        index_.clear();
        stats_ = L3SynthStats{};
        in_snapshot_ = false;
        gen_ = 0;
        drift_qty_ = unexpl_qty_ = 0;
        drift_levels_ = unexpl_levels_ = 0;
        event_index_ = 0;
    }
    // Day key of the cancel draws (call before replaying a day).
    void set_day(std::uint32_t day) noexcept {
        cfg_.day = day;
        day_key_ = day_key(cfg_.seed, day);
    }

    // Prefetch hints for a later event, in the order their results are needed. No effect on
    // the state.
    void prefetch_index(const Event& e) const noexcept {
        if (!e.is_book() || e.side > 1) return;
        index_.prefetch_slot(static_cast<Side>(e.side), e.price_ticks);
        if constexpr (kByRef) eng_.prefetch_level(static_cast<Side>(e.side), e.price_ticks);
    }
    void prefetch_state(const Event& e) const noexcept {
        if (!e.is_book() || e.side > 1) return;
        const std::uint32_t i = index_.find(static_cast<Side>(e.side), e.price_ticks);
        if (i != LevelIndex::kEmpty) prefetch(&levels_[i]);
        if constexpr (kByRef) eng_.prefetch_orders(static_cast<Side>(e.side), e.price_ticks);
    }

    template <class F = NoFill>
    void on_event(const Event& e, F&& on_fill = F{}) {
        apply_event(e, {}, on_fill, -1);
    }
    // Book row with a placement for the increase (A1-B3); other events ignore it.
    template <class F = NoFill>
    void apply_book(const Event& e, const Placement& pl, F&& on_fill = F{}) {
        apply_event(e, std::span<const Placement>(&pl, 1), on_fill, -1);
    }
    // Several placements (one per own order at the level, FIFO order): applied in
    // order, each clamped to what is left of the increase; the rest goes to the back.
    template <class F = NoFill>
    void apply_book(const Event& e, std::span<const Placement> pls, F&& on_fill = F{}) {
        apply_event(e, pls, on_fill, -1);
    }
    // Trade row whose volume is (partly) already reflected in the depth stream (A1-B2):
    // counts the event like on_event but replays only replay_qty (0..qty) as an IOC.
    template <class F = NoFill>
    void apply_trade(const Event& e, Qty replay_qty, F&& on_fill = F{}) {
        apply_event(e, {}, on_fill, replay_qty < 0 ? 0 : replay_qty);
    }
    // Moves `amount` of phantom volume from the FRONT of the (s, px) FIFO to its back
    // (front-first priority-keeping reductions + one phantom add at the back). The
    // phantom volume V is unchanged; own orders move forward. Used by the exec sim to
    // re-attribute an already-reflected trade to front-of-queue consumption (A1-B2).
    // Returns the qty actually moved (<= phantom volume at the level).
    Qty rotate_front_phantom(Side s, Px px, Qty amount) {
        const Qty v = phantom_qty(s, px);
        if (amount > v) amount = v;
        if (amount <= 0) return 0;
        NoFill nf;
        cancel_phantom(s, px, amount, v, CancelModel::Front);
        stats_.cancel_qty -= amount;  // a move, not a cancel
        const OrderId id = next_id_++;
        record(OpType::Add, id, s, px, amount);
        const ExecResult r = add_phantom(id, s, px, amount, nf);
        check(r.status);
        if (r.filled != 0) ++stats_.engine_errors;  // the level existed: cannot cross
        stats_.rotated_qty += amount;
        return amount;
    }

    // Exchange timestamp of the last depth DECREASE at (s, px), 0 if none (A1-B2).
    [[nodiscard]] Ts last_decrease_exch_ts(Side s, Px px) const {
        const std::uint32_t i = index_.find(s, px);
        return i == LevelIndex::kEmpty ? 0 : levels_[i].last_dec_exch;
    }
    // Number of events processed since reset (the event_index of the next event).
    [[nodiscard]] std::uint64_t event_index() const noexcept { return event_index_; }
    // Exchange timestamp of the last depth update at (s, px), 0 if none (A1-B2).
    [[nodiscard]] Ts last_depth_exch_ts(Side s, Px px) const {
        const std::uint32_t i = index_.find(s, px);
        return i == LevelIndex::kEmpty ? 0 : levels_[i].last_book_exch;
    }

private:
    template <class F>
    void apply_event(const Event& e, std::span<const Placement> pl, F& on_fill, Qty trade_replay) {
        ++event_index_;
        auto fw = [&](const Fill& f) {
            on_fill(f);
            if (f.maker_owner == kOwnerExchange) {
                LevelState& L = state(f.maker_side, f.px);
                L.v -= f.qty;
                L.traded = true;
                refresh(L);
            }
        };
        if (e.is_book()) {
            ++stats_.book_events;
            if (e.flags & kSnapshot) {
                if (!in_snapshot_) {
                    in_snapshot_ = true;
                    ++gen_;
                    ++stats_.snapshot_blocks;
                }
                ++stats_.snapshot_rows;
            } else if (in_snapshot_) {
                end_snapshot(fw);
            }
            if (e.side > 1 || e.qty_lots < 0 || !valid_px(e.price_ticks)) {
                ++stats_.invalid_events;
            } else {
                set_level(static_cast<Side>(e.side), e.price_ticks, e.qty_lots, e.exch_ts_us, fw, pl);
            }
        } else if (e.is_trade()) {
            ++stats_.trade_events;
            if (e.side > 1 || e.qty_lots <= 0 || !valid_px(e.price_ticks))
                ++stats_.invalid_events;
            else
                replay_trade(e, trade_replay < 0 || trade_replay > e.qty_lots ? e.qty_lots : trade_replay, fw);
        } else {
            ++stats_.invalid_events;
        }
        if (e.flags & kBatchLast) sample();
    }

public:
    // Closes a pending snapshot block (end of stream).
    template <class F = NoFill>
    void finish(F&& on_fill = F{}) {
        auto fw = [&](const Fill& f) { on_fill(f); };
        if (in_snapshot_) end_snapshot(fw);
    }

    [[nodiscard]] const L3SynthStats& stats() const noexcept { return stats_; }
    [[nodiscard]] Qty drift_qty() const noexcept { return drift_qty_; }
    [[nodiscard]] std::uint64_t drift_levels() const noexcept { return drift_levels_; }
    [[nodiscard]] Qty unexplained_drift_qty() const noexcept { return unexpl_qty_; }
    [[nodiscard]] std::uint64_t unexplained_drift_levels() const noexcept { return unexpl_levels_; }
    [[nodiscard]] Qty phantom_qty(Side s, Px px) const { return eng_.level_qty(s, px) - eng_.level_own_qty(s, px); }
    // Last L2 size seen at (s, px) (0 if never seen).
    [[nodiscard]] Qty l2_qty(Side s, Px px) const {
        const std::uint32_t i = index_.find(s, px);
        return i == LevelIndex::kEmpty ? 0 : levels_[i].x;
    }
    [[nodiscard]] std::size_t tracked_levels() const noexcept { return levels_.size(); }
    [[nodiscard]] bool in_snapshot() const noexcept { return in_snapshot_; }

private:
    struct alignas(64) LevelState {  // one cache line
        Qty x = 0;         // last L2 size
        Qty v = 0;         // phantom volume (synth view; checked against the engine)
        Qty last_dec = 0;  // size decrease of the last L2 update (0 if not a decrease)
        Qty drift = 0;     // |v - x| as counted in the aggregates
        Ts last_book_exch = 0;
        Ts last_dec_exch = 0;  // exch_ts of the last L2 update that decreased the size
        Px px = 0;
        std::uint32_t snap_gen = 0;
        Side side = Side::Bid;
        bool unexplained = false;
        bool traded = false;  // phantom volume filled since the last L2 update
        bool purged = false;  // phantom volume purged (uncross) since the last L2 update
    };
    static_assert(sizeof(LevelState) == 64);

    LevelState& state(Side s, Px px) {
        std::uint32_t i = index_.find(s, px);
        if (i == LevelIndex::kEmpty) [[unlikely]] {
            i = static_cast<std::uint32_t>(levels_.size());
            index_.set(s, px, i);
            LevelState L;
            L.px = px;
            L.side = s;
            levels_.push_back(L);
        }
        return levels_[i];
    }

    void refresh(LevelState& L) noexcept {
        if (L.drift) {
            drift_qty_ -= L.drift;
            --drift_levels_;
            if (L.unexplained) {
                unexpl_qty_ -= L.drift;
                --unexpl_levels_;
            }
        }
        const Qty d = L.v > L.x ? L.v - L.x : L.x - L.v;
        L.drift = d;
        L.unexplained = d != 0 && !L.traded && !L.purged;
        if (d) {
            drift_qty_ += d;
            ++drift_levels_;
            if (L.unexplained) {
                unexpl_qty_ += d;
                ++unexpl_levels_;
            }
        }
    }

    void sample() noexcept {
        ++stats_.batch_ends;
        if (drift_qty_) {
            ++stats_.batch_ends_drift;
            stats_.sum_drift_qty += static_cast<double>(drift_qty_);
            if (drift_qty_ > stats_.max_drift_qty) stats_.max_drift_qty = drift_qty_;
            if (drift_levels_ > stats_.max_drift_levels) stats_.max_drift_levels = drift_levels_;
        }
        if (unexpl_qty_) {
            ++stats_.batch_ends_unexplained;
            if (unexpl_qty_ > stats_.max_unexplained_qty) stats_.max_unexplained_qty = unexpl_qty_;
        }
        const std::size_t live = eng_.order_count();
        if (live > stats_.max_live_orders) stats_.max_live_orders = live;
    }

    void record(OpType t, OrderId id, Side s, Px px, Qty q, OrderId ref = 0) {
        if (rec_) rec_->push_back(MeOp{id, q, ref, px, t, s, kOwnerExchange, 0});
    }
    void check(Status st) noexcept {
        if (st != Status::Ok) ++stats_.engine_errors;
    }

    // Phantom orders are unregistered and reached by reference when the engine can do that
    // (MatchingEngine); the reference engine does the same by id, which makes it the oracle
    // for both the matching and this shortcut.
    static constexpr bool kByRef = requires(Engine& e) { e.cancel_ref(0u); };
    struct Phantom {
        OrderInfo o;
        std::uint32_t ref;
    };
    template <class F>
    ExecResult add_phantom(OrderId id, Side s, Px px, Qty q, F& f) {
        if constexpr (kByRef) return eng_.add_unregistered(id, s, px, q, f, kOwnerExchange);
        else return eng_.add_limit(id, s, px, q, f, kOwnerExchange);
    }
    Status add_phantom_before(OrderId id, OrderId before, Qty q) {
        if constexpr (kByRef) return eng_.add_before_unregistered(id, before, q, kOwnerExchange);
        else return eng_.add_before(id, before, q, kOwnerExchange);
    }
    void cancel_phantom_order(const Phantom& p) {
        if constexpr (kByRef) eng_.cancel_ref(p.ref);
        else check(eng_.cancel(p.o.id));
    }
    void reduce_phantom_order(const Phantom& p, Qty q) {
        if constexpr (kByRef) eng_.reduce_ref(p.ref, q);
        else check(eng_.modify(p.o.id, p.o.px, q).status);
    }
    // Orders of a level, oldest first (or newest first): fn(ref, info) -> bool.
    template <bool Rev, class Fn>
    void walk(Side s, Px px, Fn&& fn) const {
        if constexpr (kByRef) {
            if constexpr (Rev) eng_.for_each_ref_rev(s, px, fn);
            else eng_.for_each_ref(s, px, fn);
        } else {
            const auto f = [&](const OrderInfo& o) { return fn(0u, o); };
            if constexpr (Rev) eng_.for_each_order_rev(s, px, f);
            else eng_.for_each_order(s, px, f);
        }
    }

    // Removes every phantom order at (s, px). Returns the qty removed.
    Qty purge_level(Side s, Px px) {
        scratch_.clear();
        Qty sum = 0;
        walk<false>(s, px, [&](std::uint32_t ref, const OrderInfo& o) {
            if (o.owner == kOwnerExchange) {
                scratch_.push_back({o, ref});
                sum += o.qty;
            }
            return true;
        });
        for (const Phantom& p : scratch_) {
            record(OpType::Cancel, p.o.id, s, px, 0);
            cancel_phantom_order(p);
            ++stats_.cancels_full;
        }
        return sum;
    }

    // Removes d (> 0, <= phantom volume v) from phantom orders at (s, px).
    void cancel_phantom(Side s, Px px, Qty d, Qty v, CancelModel model) {
        stats_.cancel_qty += d;
        auto take = [&](const Phantom& p, Qty c) {
            if (c >= p.o.qty) {
                record(OpType::Cancel, p.o.id, s, px, 0);
                cancel_phantom_order(p);
                ++stats_.cancels_full;
            } else {
                record(OpType::Modify, p.o.id, s, px, p.o.qty - c);
                reduce_phantom_order(p, p.o.qty - c);
                ++stats_.cancels_partial;
            }
        };
        if (model == CancelModel::Uniform) {
            std::uint32_t k = 0;
            while (d > 0) {
                const std::uint64_t h = keyed_hash(day_key_, s, px, event_index_, k++);
                const Qty r = static_cast<Qty>(uniform_below(h, static_cast<std::uint64_t>(v)));
                // The picked order is the phantom order holding lot r (lots numbered
                // front to back). Walk from the nearer end: from the back, the same order
                // holds lot v - 1 - r numbered back to front (identical pick, ~half the
                // walk on average; M4 perf).
                const bool from_front = r < v - r;
                const Qty target = from_front ? r : v - 1 - r;
                Qty cum = 0;
                Phantom pick{};
                bool found = false;
                auto find_lot = [&](std::uint32_t ref, const OrderInfo& o) {
                    if (o.owner != kOwnerExchange) return true;
                    cum += o.qty;
                    if (cum > target) {
                        pick = {o, ref};
                        found = true;
                        return false;
                    }
                    return true;
                };
                if (from_front)
                    walk<false>(s, px, find_lot);
                else
                    walk<true>(s, px, find_lot);
                if (!found) {  // engine/synth disagreement; never expected
                    ++stats_.engine_errors;
                    return;
                }
                ++stats_.uniform_picks;
                const Qty c = pick.o.qty < d ? pick.o.qty : d;
                take(pick, c);
                d -= c;
                v -= c;
            }
            return;
        }
        // Front / Back: collect the orders to touch first (the walk must not mutate).
        scratch_.clear();
        Qty need = d;
        auto collect = [&](std::uint32_t ref, const OrderInfo& o) {
            if (o.owner != kOwnerExchange) return true;
            scratch_.push_back({o, ref});
            need -= o.qty;
            return need > 0;
        };
        if (model == CancelModel::Front)
            walk<false>(s, px, collect);
        else
            walk<true>(s, px, collect);
        for (const Phantom& p : scratch_) {
            const Qty c = p.o.qty < d ? p.o.qty : d;
            take(p, c);
            d -= c;
        }
        if (d > 0) ++stats_.engine_errors;
    }

    template <class Fw>
    void set_level(Side s, Px px, Qty x, Ts exch_ts, Fw& fw, std::span<const Placement> pls) {
        LevelState* L = &state(s, px);
        if (in_snapshot_) L->snap_gen = gen_;
        const Qty v = phantom_qty(s, px);
        if (v != L->v) ++stats_.v_mismatch;
        if (L->traded) {
            if (x == v) {
                ++stats_.recon_exact;
            } else if (x > v) {
                ++stats_.recon_readd;
                stats_.recon_readd_qty += x - v;
            } else {
                ++stats_.recon_extra_cancel;
                stats_.recon_extra_cancel_qty += v - x;
            }
        }
        L->last_dec = x < L->x ? L->x - x : 0;
        L->last_book_exch = exch_ts;
        if (L->last_dec > 0) L->last_dec_exch = exch_ts;
        L->x = x;
        L->traded = false;
        L->purged = false;
        Qty v_new = x;
        if (x > v) {
            uncross(s, px);
            L = &state(s, px);  // uncross may grow levels_
            Qty inc = x - v;
            v_new = v;
            for (const Placement& pl : pls) {
                if (inc <= 0 || pl.ahead_qty <= 0) continue;
                OrderInfo own{};
                if (eng_.get(pl.ahead_of, own) && own.side == s && own.px == px) {
                    const Qty a = pl.ahead_qty < inc ? pl.ahead_qty : inc;
                    const OrderId id = next_id_++;
                    record(OpType::AddBefore, id, s, px, a, pl.ahead_of);
                    const Status st = add_phantom_before(id, pl.ahead_of, a);
                    check(st);
                    ++stats_.phantom_adds_ahead;
                    stats_.add_qty += a;
                    if (st == Status::Ok) v_new += a;
                    inc -= a;
                }
            }
            if (inc > 0) {
                const OrderId id = next_id_++;
                record(OpType::Add, id, s, px, inc);
                const ExecResult r = add_phantom(id, s, px, inc, fw);
                check(r.status);
                ++stats_.phantom_adds;
                stats_.add_qty += inc;
                v_new += r.status == Status::Ok ? r.remaining : 0;
            }
            L = &state(s, px);
        } else if (x < v) {
            cancel_phantom(s, px, v - x, v, cfg_.cancel_model);
            L = &state(s, px);
        }
        L->v = v_new;
        refresh(*L);
    }

    // Purges opposite-side phantom levels that a phantom add at (s, px) would cross.
    void uncross(Side s, Px px) {
        const Side o = s == Side::Bid ? Side::Ask : Side::Bid;
        for (;;) {
            const Px b = o == Side::Ask ? eng_.best_ask() : eng_.best_bid();
            if (o == Side::Ask ? (b == kNoAsk || b > px) : (b == kNoBid || b < px)) return;
            const Qty q = purge_level(o, b);
            if (q == 0) return;  // only own orders left there: the add will trade with them
            ++stats_.uncross_levels;
            stats_.uncross_qty += q;
            LevelState& L = state(o, b);
            L.v -= q;
            L.purged = true;
            refresh(L);
        }
    }

    template <class Fw>
    void replay_trade(const Event& e, Qty t, Fw& fw) {
        const Side taker = e.side == 0 ? Side::Bid : Side::Ask;
        const Side maker = e.side == 0 ? Side::Ask : Side::Bid;
        const Px px = e.price_ticks;
        if (t < e.qty_lots) {
            ++stats_.trades_reflected;
            stats_.reflected_qty += e.qty_lots - t;
        }
        if (t <= 0) return;
        const std::uint32_t li = index_.find(maker, px);
        if (li != LevelIndex::kEmpty) {
            ++stats_.trades_at_known_level;
            const LevelState& L = levels_[li];
            if (L.last_dec > 0 && L.last_book_exch >= e.exch_ts_us) {
                ++stats_.dec_before_trade;
                stats_.dec_before_trade_qty += L.last_dec < t ? L.last_dec : t;
            }
        }
        const OrderId id = next_taker_++;
        record(OpType::Ioc, id, taker, px, t);
        Qty through = 0, own = 0;
        auto f2 = [&](const Fill& f) {
            if (f.px != px) through += f.qty;
            if (f.maker_owner != kOwnerExchange) own += f.qty;
            fw(f);
        };
        const ExecResult r = eng_.add_ioc(id, taker, px, t, f2);
        check(r.status);
        stats_.trade_qty += t;
        stats_.trade_filled_qty += r.filled;
        stats_.trade_unfilled_qty += r.remaining;
        stats_.trade_through_qty += through;
        stats_.trade_own_qty += own;
        if (r.remaining > 0) ++stats_.trades_unfilled;
    }

    template <class Fw>
    void end_snapshot(Fw& fw) {
        in_snapshot_ = false;
        for (std::size_t i = 0; i < levels_.size(); ++i) {
            LevelState& L = levels_[i];
            if (L.snap_gen == gen_ || (L.x == 0 && L.v == 0)) continue;
            const Qty v = L.v;
            ++stats_.snapshot_levels_cleared;
            stats_.snapshot_qty_cleared += v;
            set_level(L.side, L.px, 0, L.last_book_exch, fw, {});  // never grows levels_
        }
    }

    Engine& eng_;
    L3SynthConfig cfg_;
    OrderId next_id_;
    OrderId next_taker_;
    std::uint64_t day_key_;
    LevelIndex index_;                 // (side, px) -> levels_ index
    std::vector<LevelState> levels_;   // never shrinks within a day
    std::vector<Phantom> scratch_;
    std::vector<MeOp>* rec_ = nullptr;
    L3SynthStats stats_;
    bool in_snapshot_ = false;
    std::uint32_t gen_ = 0;
    std::uint64_t event_index_ = 0;
    Qty drift_qty_ = 0, unexpl_qty_ = 0;
    std::uint64_t drift_levels_ = 0, unexpl_levels_ = 0;
};

}  // namespace mmsim
