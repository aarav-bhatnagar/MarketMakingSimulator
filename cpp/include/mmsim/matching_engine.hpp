#pragma once
// L3 price-time-priority matching engine (SPEC §4.1).
//
// Two engines with the same interface (checked by the MatchingEngineApi concept):
//
//   MatchingEngine     optimised. Dense ladder of per-price FIFO queues over a window
//                      of W ticks + a sorted flat far store outside it; intrusive
//                      doubly-linked FIFO of 32-bit pool indices per level; two-level
//                      occupancy bitmap per side for find-next-best; fixed OrderPool
//                      and open-addressing IdMap. No allocation in steady state.
//   RefMatchingEngine  v0 reference: std::map<Px, std::list<Order>> per side +
//                      std::unordered_map<id, list iterator>. Correctness oracle for
//                      the randomized differential tests and the "before" benchmark.
//
// Semantics (both engines, bit-identical behaviour):
// * add_limit(id, side, px, qty): side Bid = buy. Matches against the opposite side
//   while the best opposite price is at or better than px, best price first then FIFO,
//   across as many levels as needed; the remainder rests at the back of the px queue.
// * add_market(taker, side, qty): matches as far as liquidity allows; the remainder is
//   reported as unfilled (ExecResult::remaining) and never rests.
// * add_ioc(taker, side, px, qty): like add_market but stops at limit px (used to
//   replay trade prints, §5). Taker IDs of market/IOC orders are not registered.
// * add_before(id, before, qty): rests a new order directly ahead of resting order
//   `before` at its price (never matches; queue-position placement, SPEC §5 A1-B3).
// * cancel(id): O(1).
// * modify(id, px, qty): same px and qty <= current qty -> reduced in place, priority
//   kept; a price change or a qty increase -> cancel + re-add at the back (may cross).
// * Errors are values: Status. Validation order: InvalidQty, InvalidPrice, then the ID
//   (UnknownId / DuplicateId), then PoolFull. A rejected call changes nothing.
//   PoolFull (extension of SPEC's list) is returned by add_limit when the engine holds
//   max_orders live orders, checked before any matching.
// * Fills are reported through a caller-supplied functor, invoked synchronously, in
//   execution order, with no allocation: on_fill(const Fill&). The functor must not
//   call back into the engine. maker_remaining is the maker's qty after the fill.
// * Every order carries an `owner` byte (0 = exchange/phantom liquidity, non-zero =
//   ours). Ownership never changes matching; each level tracks own_qty separately so
//   l3_synth can compute phantom volume = qty - own_qty (M4 hook).
//
// Hot path (optimised engine): no allocation, no exceptions, no virtual calls; the
// fill functor is a template parameter and is inlined.

#include <algorithm>
#include <bit>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <list>
#include <map>
#include <unordered_map>
#include <vector>

#include "mmsim/id_map.hpp"
#include "mmsim/order_pool.hpp"
#include "mmsim/prefetch.hpp"
#include "mmsim/types.hpp"

namespace mmsim {

using OrderId = std::uint64_t;

enum class Status : std::uint8_t { Ok = 0, UnknownId, DuplicateId, InvalidQty, InvalidPrice, PoolFull };
[[nodiscard]] const char* to_string(Status s) noexcept;

inline constexpr std::uint8_t kOwnerExchange = 0;  // phantom / exchange liquidity
inline constexpr std::uint8_t kOwnerSelf = 1;      // our own orders (M4)

struct Fill {
    OrderId maker_id;
    OrderId taker_id;
    Qty qty;
    Qty maker_remaining;
    Px px;
    Side maker_side;
    std::uint8_t maker_owner;
    friend constexpr bool operator==(const Fill&, const Fill&) = default;
};

// add_limit / modify: remaining = qty left resting. add_market / add_ioc: remaining =
// unfilled qty (discarded). cancel via apply_op: filled = remaining = 0.
struct ExecResult {
    Status status = Status::Ok;
    Qty filled = 0;
    Qty remaining = 0;
    friend constexpr bool operator==(const ExecResult&, const ExecResult&) = default;
};

struct OrderInfo {
    OrderId id;
    Qty qty;
    Px px;
    Side side;
    std::uint8_t owner;
    friend constexpr bool operator==(const OrderInfo&, const OrderInfo&) = default;
};

struct LevelView {
    Px px;
    Qty qty;      // total resting qty
    Qty own_qty;  // qty of orders with owner != 0
    std::uint32_t count;
    friend constexpr bool operator==(const LevelView&, const LevelView&) = default;
};

struct NoFill {
    constexpr void operator()(const Fill&) const noexcept {}
};

struct EngineStats {
    std::uint64_t adds = 0;      // accepted add_limit
    std::uint64_t cancels = 0;   // accepted cancel
    std::uint64_t modifies = 0;  // accepted modify
    std::uint64_t takers = 0;    // accepted add_market / add_ioc
    std::uint64_t fills = 0;
    std::uint64_t rejects = 0;
    std::uint64_t recenters = 0;      // MatchingEngine only
    std::uint64_t far_levels = 0;     // MatchingEngine only: levels created outside the window
};

[[nodiscard]] constexpr bool valid_px(Px px) noexcept { return px > 0 && px < kNoAsk; }

// One engine operation (recorded L3 flow, synthetic flow, benchmarks).
enum class OpType : std::uint8_t { Add = 0, Cancel, Modify, Market, Ioc, AddBefore };
struct MeOp {
    OrderId id;   // order id (Add/Cancel/Modify/AddBefore) or taker id (Market/Ioc)
    Qty qty;
    OrderId ref;  // AddBefore: the order to insert ahead of (0 otherwise)
    Px px;
    OpType type;
    Side side;
    std::uint8_t owner;
    std::uint8_t pad;
};
static_assert(sizeof(MeOp) == 32);

namespace detail {
constexpr std::uint64_t mask_upto(int i) noexcept {  // bits [0, i]
    return i == 63 ? ~std::uint64_t{0} : (std::uint64_t{1} << (i + 1)) - 1;
}
constexpr std::uint64_t mask_from(int i) noexcept { return ~std::uint64_t{0} << i; }  // bits [i, 63]
// Two-level occupancy bitmap: one bit per tick, one summary bit per 64-bit word.
class Bitmap2 {
public:
    void init(int nbits) {  // nbits: multiple of 4096
        n_ = nbits;
        bits_.assign(static_cast<std::size_t>(nbits / 64), 0);
        sum_.assign(static_cast<std::size_t>(nbits / 4096), 0);
    }
    void set(int i) noexcept {
        const int w = i >> 6;
        bits_[static_cast<std::size_t>(w)] |= std::uint64_t{1} << (i & 63);
        sum_[static_cast<std::size_t>(w >> 6)] |= std::uint64_t{1} << (w & 63);
    }
    void clear(int i) noexcept {
        const int w = i >> 6;
        std::uint64_t& word = bits_[static_cast<std::size_t>(w)];
        word &= ~(std::uint64_t{1} << (i & 63));
        if (word == 0) sum_[static_cast<std::size_t>(w >> 6)] &= ~(std::uint64_t{1} << (w & 63));
    }
    [[nodiscard]] bool test(int i) const noexcept {
        return (bits_[static_cast<std::size_t>(i >> 6)] >> (i & 63)) & 1u;
    }
    // Highest set bit <= i, or -1.
    [[nodiscard]] int highest_at_or_below(int i) const noexcept;
    // Lowest set bit >= i, or n.
    [[nodiscard]] int lowest_at_or_above(int i) const noexcept;
    // Calls fn(i) for every set bit in ascending order.
    template <class Fn>
    void for_each_set(Fn&& fn) const {
        for (std::size_t w = 0; w < bits_.size(); ++w) {
            std::uint64_t word = bits_[w];
            while (word) {
                fn(static_cast<int>((w << 6) + static_cast<std::size_t>(std::countr_zero(word))));
                word &= word - 1;
            }
        }
    }
    void reset_all() noexcept {
        std::fill(bits_.begin(), bits_.end(), 0);
        std::fill(sum_.begin(), sum_.end(), 0);
    }
    [[nodiscard]] int size() const noexcept { return n_; }

private:
    std::vector<std::uint64_t> bits_;
    std::vector<std::uint64_t> sum_;
    int n_ = 0;
};

inline int Bitmap2::highest_at_or_below(int i) const noexcept {
    if (i < 0) return -1;
    int w = i >> 6;
    const std::uint64_t m = bits_[static_cast<std::size_t>(w)] & mask_upto(i & 63);
    if (m) return (w << 6) + 63 - std::countl_zero(m);
    if (w == 0) return -1;
    --w;
    int s = w >> 6;
    std::uint64_t sm = sum_[static_cast<std::size_t>(s)] & mask_upto(w & 63);
    for (;;) {
        if (sm) {
            const int word = (s << 6) + 63 - std::countl_zero(sm);
            return (word << 6) + 63 - std::countl_zero(bits_[static_cast<std::size_t>(word)]);
        }
        if (s == 0) return -1;
        --s;
        sm = sum_[static_cast<std::size_t>(s)];
    }
}

inline int Bitmap2::lowest_at_or_above(int i) const noexcept {
    if (i >= n_) return n_;
    if (i < 0) i = 0;
    int w = i >> 6;
    const std::uint64_t m = bits_[static_cast<std::size_t>(w)] & mask_from(i & 63);
    if (m) return (w << 6) + std::countr_zero(m);
    const int nwords = n_ >> 6;
    if (w + 1 >= nwords) return n_;
    ++w;
    int s = w >> 6;
    const int nsum = static_cast<int>(sum_.size());
    std::uint64_t sm = sum_[static_cast<std::size_t>(s)] & mask_from(w & 63);
    for (;;) {
        if (sm) {
            const int word = (s << 6) + std::countr_zero(sm);
            return (word << 6) + std::countr_zero(bits_[static_cast<std::size_t>(word)]);
        }
        if (++s >= nsum) return n_;
        sm = sum_[static_cast<std::size_t>(s)];
    }
}
}  // namespace detail

// ====================================================================== optimised
class MatchingEngine {
public:
    // 2^20 ticks: BTCUSDT (0.1) +-$52k, ETHUSDT (0.01) +-$5.2k around mid; 2 x 32 MiB of
    // level queues (only touched cache lines matter).
    static constexpr int kDefaultWindow = 1 << 20;
    struct Config {
        int window_ticks = kDefaultWindow;       // rounded up to a multiple of 4096
        std::size_t max_orders = std::size_t{1} << 20;  // live resting orders
        std::size_t far_reserve = 4096;          // far-store capacity per side
        std::size_t max_registered = 0;          // orders in the id map; 0 = max_orders
    };

    MatchingEngine() : MatchingEngine(Config{}) {}
    explicit MatchingEngine(const Config& cfg);
    MatchingEngine(const MatchingEngine&) = delete;
    MatchingEngine& operator=(const MatchingEngine&) = delete;

    template <class F = NoFill>
    ExecResult add_limit(OrderId id, Side side, Px px, Qty qty, F&& on_fill = F{},
                         std::uint8_t owner = kOwnerExchange) noexcept {
        if (qty <= 0) return reject(Status::InvalidQty);
        if (!valid_px(px)) return reject(Status::InvalidPrice);
        if (ids_.find(id) != IdMap::kEmpty) return reject(Status::DuplicateId);
        if (pool_.full() || ids_.size() >= ids_.max_entries()) return reject(Status::PoolFull);
        ++stats_.adds;
        const ExecResult r = place(id, side, px, qty, on_fill, owner, true);
        if (dirty_) maybe_recenter();
        return r;
    }

    template <class F = NoFill>
    ExecResult add_market(OrderId taker, Side side, Qty qty, F&& on_fill = F{}) noexcept {
        if (qty <= 0) return reject(Status::InvalidQty);
        ++stats_.takers;
        const Qty rem = side == Side::Bid ? match<true>(taker, kNoAsk, qty, on_fill)
                                          : match<false>(taker, kNoBid, qty, on_fill);
        if (dirty_) maybe_recenter();
        return {Status::Ok, qty - rem, rem};
    }

    template <class F = NoFill>
    ExecResult add_ioc(OrderId taker, Side side, Px px, Qty qty, F&& on_fill = F{}) noexcept {
        if (qty <= 0) return reject(Status::InvalidQty);
        if (!valid_px(px)) return reject(Status::InvalidPrice);
        ++stats_.takers;
        const Qty rem = side == Side::Bid ? match<true>(taker, px, qty, on_fill) : match<false>(taker, px, qty, on_fill);
        if (dirty_) maybe_recenter();
        return {Status::Ok, qty - rem, rem};
    }

    // Rests a new order of qty immediately AHEAD of resting order `before` (same side and
    // price). Never matches. Used by l3_synth to place phantom volume ahead of one of our
    // orders (SPEC §5 A1-B3). Validation: InvalidQty, UnknownId (before), DuplicateId, PoolFull.
    Status add_before(OrderId id, OrderId before, Qty qty, std::uint8_t owner = kOwnerExchange) noexcept {
        if (qty <= 0) return reject(Status::InvalidQty).status;
        const std::uint32_t nb = ids_.find(before);
        if (nb == IdMap::kEmpty) return reject(Status::UnknownId).status;
        if (ids_.find(id) != IdMap::kEmpty) return reject(Status::DuplicateId).status;
        if (pool_.full() || ids_.size() >= ids_.max_entries()) return reject(Status::PoolFull).status;
        insert_before(id, nb, qty, owner, true);
        return Status::Ok;
    }

    Status cancel(OrderId id) noexcept {
        const std::uint32_t n = ids_.find(id);
        if (n == IdMap::kEmpty) return reject(Status::UnknownId).status;
        ++stats_.cancels;
        unlink_order(n);
        ids_.erase(id);
        free_node(n);
        if (dirty_) maybe_recenter();
        return Status::Ok;
    }

    // ---- orders by reference (M9). l3_synth owns millions of phantom orders whose ids come
    // from its own counter and which it only reaches by walking a level, so the id map would
    // cost several cache misses per order for nothing. An unregistered order rests, matches
    // and reports fills like any other, but cancel(id), modify(id), get(id) and add_before(id)
    // do not know it. Its id must be non-zero and never used before (not checked).
    // A reference (pool index) is valid while its order rests; alive(ref, id) tells.
    using OrderRef = std::uint32_t;
    static constexpr OrderRef kNoRef = kNil;

    template <class F = NoFill>
    ExecResult add_unregistered(OrderId id, Side side, Px px, Qty qty, F&& on_fill = F{},
                                std::uint8_t owner = kOwnerExchange) noexcept {
        if (qty <= 0) return reject(Status::InvalidQty);
        if (!valid_px(px)) return reject(Status::InvalidPrice);
        if (pool_.full()) return reject(Status::PoolFull);
        ++stats_.adds;
        const ExecResult r = place(id, side, px, qty, on_fill, owner, false);
        if (dirty_) maybe_recenter();
        return r;
    }
    // add_before with an unregistered new order and a registered `before`.
    Status add_before_unregistered(OrderId id, OrderId before, Qty qty, std::uint8_t owner = kOwnerExchange) noexcept {
        if (qty <= 0) return reject(Status::InvalidQty).status;
        const std::uint32_t nb = ids_.find(before);
        if (nb == IdMap::kEmpty) return reject(Status::UnknownId).status;
        if (pool_.full()) return reject(Status::PoolFull).status;
        insert_before(id, nb, qty, owner, false);
        return Status::Ok;
    }
    // add_before ahead of a live reference; the new order is registered.
    Status add_before_ref(OrderId id, OrderRef before, Qty qty, std::uint8_t owner = kOwnerExchange) noexcept {
        if (qty <= 0) return reject(Status::InvalidQty).status;
        if (ids_.find(id) != IdMap::kEmpty) return reject(Status::DuplicateId).status;
        if (pool_.full() || ids_.size() >= ids_.max_entries()) return reject(Status::PoolFull).status;
        insert_before(id, before, qty, owner, true);
        return Status::Ok;
    }
    // Cancels, or lowers the quantity to new_qty (0 < new_qty <= current; priority kept), of
    // a live reference.
    void cancel_ref(OrderRef n) noexcept {
        ++stats_.cancels;
        const Node& o = pool_[n];
        if (o.registered) ids_.erase(o.id);
        unlink_order(n);
        free_node(n);
        if (dirty_) maybe_recenter();
    }
    void reduce_ref(OrderRef n, Qty new_qty) noexcept {
        ++stats_.modifies;
        Node& o = pool_[n];
        const Qty d = o.qty - new_qty;
        o.qty = new_qty;
        Queue& q = queue_of(o);
        q.qty -= d;
        if (o.owner) q.own_qty -= d;
    }
    // Does the order `id` that had this reference still rest?
    [[nodiscard]] bool alive(OrderRef n, OrderId id) const noexcept { return pool_[n].id == id; }
    // for_each_order with references: fn(OrderRef, const OrderInfo&) -> bool.
    template <class Fn>
    void for_each_ref(Side side, Px px, Fn&& fn) const {
        const Queue* q = find_queue(side, px);
        if (!q) return;
        for (std::uint32_t i = q->head; i != kNil; i = pool_[i].next)
            if (!fn(i, info(pool_[i]))) return;
    }
    template <class Fn>
    void for_each_ref_rev(Side side, Px px, Fn&& fn) const {
        const Queue* q = find_queue(side, px);
        if (!q) return;
        for (std::uint32_t i = q->tail; i != kNil; i = pool_[i].prev)
            if (!fn(i, info(pool_[i]))) return;
    }
    // Prefetch the queue of a level; later, the two end orders of that queue.
    void prefetch_level(Side side, Px px) const noexcept {
        const std::int64_t i = static_cast<std::int64_t>(px) - base_;
        if (static_cast<std::uint64_t>(i) < static_cast<std::uint64_t>(w_)) prefetch(&book(side).lv[static_cast<std::size_t>(i)]);
    }
    void prefetch_orders(Side side, Px px) const noexcept {
        const std::int64_t i = static_cast<std::int64_t>(px) - base_;
        if (static_cast<std::uint64_t>(i) >= static_cast<std::uint64_t>(w_)) return;
        const Queue& q = book(side).lv[static_cast<std::size_t>(i)];
        if (q.head == kNil) return;
        prefetch(&pool_[q.head]);
        prefetch(&pool_[q.tail]);
    }

    template <class F = NoFill>
    ExecResult modify(OrderId id, Px px, Qty qty, F&& on_fill = F{}) noexcept {
        if (qty <= 0) return reject(Status::InvalidQty);
        if (!valid_px(px)) return reject(Status::InvalidPrice);
        const std::uint32_t n = ids_.find(id);
        if (n == IdMap::kEmpty) return reject(Status::UnknownId);
        ++stats_.modifies;
        Node& o = pool_[n];
        if (px == o.px && qty <= o.qty) {  // keeps priority
            const Qty d = o.qty - qty;
            if (d != 0) {
                o.qty = qty;
                Queue& q = queue_of(o);
                q.qty -= d;
                if (o.owner) q.own_qty -= d;
            }
            return {Status::Ok, 0, qty};
        }
        const Side side = o.side;
        const std::uint8_t owner = o.owner;
        unlink_order(n);
        ids_.erase(id);
        free_node(n);
        const ExecResult r = place(id, side, px, qty, on_fill, owner, true);
        if (dirty_) maybe_recenter();
        return r;
    }

    // Removes every order (keeps stats). O(window/64 + live orders + pool capacity).
    void clear() noexcept;
    void reset_stats() noexcept { stats_ = EngineStats{}; }

    // ---- queries
    [[nodiscard]] Px best_bid() const noexcept;  // kNoBid if empty
    [[nodiscard]] Px best_ask() const noexcept;  // kNoAsk if empty
    [[nodiscard]] Qty level_qty(Side side, Px px) const noexcept;
    [[nodiscard]] Qty level_own_qty(Side side, Px px) const noexcept;
    [[nodiscard]] std::uint32_t level_order_count(Side side, Px px) const noexcept;
    [[nodiscard]] std::size_t order_count() const noexcept { return pool_.live(); }
    [[nodiscard]] std::size_t level_count(Side side) const noexcept;
    [[nodiscard]] bool get(OrderId id, OrderInfo& out) const noexcept;
    [[nodiscard]] const EngineStats& stats() const noexcept { return stats_; }
    [[nodiscard]] int window_size() const noexcept { return w_; }
    [[nodiscard]] std::int64_t window_base() const noexcept { return base_; }
    [[nodiscard]] std::size_t far_level_count(Side side) const noexcept { return book(side).far.size(); }
    [[nodiscard]] std::size_t max_orders() const noexcept { return pool_.capacity(); }

    // Levels best-first: fn(const LevelView&) -> bool (false stops). Returns levels visited.
    template <class Fn>
    int for_each_level(Side side, Fn&& fn) const {
        return side == Side::Bid ? walk_levels<true>(fn) : walk_levels<false>(fn);
    }
    // Orders of one level in FIFO order (or reverse): fn(const OrderInfo&) -> bool.
    template <class Fn>
    void for_each_order(Side side, Px px, Fn&& fn) const {
        const Queue* q = find_queue(side, px);
        if (!q) return;
        for (std::uint32_t i = q->head; i != kNil; i = pool_[i].next)
            if (!fn(info(pool_[i]))) return;
    }
    template <class Fn>
    void for_each_order_rev(Side side, Px px, Fn&& fn) const {
        const Queue* q = find_queue(side, px);
        if (!q) return;
        for (std::uint32_t i = q->tail; i != kNil; i = pool_[i].prev)
            if (!fn(info(pool_[i]))) return;
    }

private:
    struct Node {  // 32 bytes, one pool slot
        OrderId id;  // 0 in a free slot that was used before
        Qty qty;
        Px px;
        std::uint32_t next;
        std::uint32_t prev;
        Side side;
        std::uint8_t owner;
        bool registered;  // in ids_
        std::uint8_t pad;
    };
    static_assert(sizeof(Node) == 32);
    struct Queue {  // 32 bytes, one ladder slot
        std::uint32_t head;
        std::uint32_t tail;
        std::uint32_t count;
        std::uint32_t pad;
        Qty qty;
        Qty own_qty;
    };
    static_assert(sizeof(Queue) == 32);
    static constexpr Queue kEmptyQueue{kNil, kNil, 0, 0, 0, 0};
    struct FarLevel {
        Px px;
        Queue q;
    };
    struct Book {
        std::vector<Queue> lv;
        detail::Bitmap2 bits;
        std::vector<FarLevel> far;  // ascending px, all outside [base, base + W)
        int best = 0;               // bid: highest ladder idx or -1; ask: lowest or W
        int count = 0;              // non-empty ladder levels
    };

    static OrderInfo info(const Node& o) noexcept { return OrderInfo{o.id, o.qty, o.px, o.side, o.owner}; }
    [[nodiscard]] Book& book(Side s) noexcept { return s == Side::Bid ? bid_ : ask_; }
    [[nodiscard]] const Book& book(Side s) const noexcept { return s == Side::Bid ? bid_ : ask_; }

    ExecResult reject(Status s) noexcept {
        ++stats_.rejects;
        return {s, 0, 0};
    }

    // Best queue of a side (far store included). far_idx = index into far (or -1).
    template <bool IsBid>
    Queue* top(Book& b, Px& px, std::ptrdiff_t& far_idx) noexcept {
        if (!b.far.empty()) [[unlikely]] {
            const std::size_t fi = IsBid ? b.far.size() - 1 : 0;
            FarLevel& f = b.far[fi];
            const bool far_best = IsBid ? (b.best < 0 || static_cast<std::int64_t>(f.px) >= base_ + w_)
                                        : (b.best >= w_ || static_cast<std::int64_t>(f.px) < base_);
            if (far_best) {
                px = f.px;
                far_idx = static_cast<std::ptrdiff_t>(fi);
                return &f.q;
            }
        }
        if (IsBid ? b.best < 0 : b.best >= w_) return nullptr;
        px = static_cast<Px>(base_ + b.best);
        far_idx = -1;
        return &b.lv[static_cast<std::size_t>(b.best)];
    }

    void free_node(std::uint32_t n) noexcept {
        pool_[n].id = 0;
        pool_.release(n);
    }

    // Rests a new order directly ahead of node nb (checks are done by the caller).
    void insert_before(OrderId id, std::uint32_t nb, Qty qty, std::uint8_t owner, bool reg) noexcept {
        ++stats_.adds;
        const std::uint32_t n = pool_.alloc();
        if (reg) ids_.insert(id, n);
        Node& b = pool_[nb];
        Queue& q = queue_of(b);
        Node& o = pool_[n];
        o.id = id;
        o.qty = qty;
        o.px = b.px;
        o.next = nb;
        o.prev = b.prev;
        o.side = b.side;
        o.owner = owner;
        o.registered = reg;
        o.pad = 0;
        if (b.prev != kNil)
            pool_[b.prev].next = n;
        else
            q.head = n;
        b.prev = n;
        ++q.count;
        q.qty += qty;
        if (owner) q.own_qty += qty;
    }

    // Matches a taker against the opposite side up to limit; returns the unfilled qty.
    template <bool TakerBuy, class F>
    Qty match(OrderId taker, Px limit, Qty qty, F& on_fill) noexcept {
        constexpr bool kMakerBid = !TakerBuy;
        constexpr Side kMakerSide = TakerBuy ? Side::Ask : Side::Bid;
        Book& b = TakerBuy ? ask_ : bid_;
        while (qty > 0) {
            Px px;
            std::ptrdiff_t far_idx;
            Queue* q = top<kMakerBid>(b, px, far_idx);
            if (!q) break;
            if (TakerBuy ? px > limit : px < limit) break;
            std::uint32_t i = q->head;
            for (;;) {
                Node& o = pool_[i];
                const Qty x = o.qty < qty ? o.qty : qty;
                o.qty -= x;
                q->qty -= x;
                if (o.owner) q->own_qty -= x;
                qty -= x;
                ++stats_.fills;
                on_fill(Fill{o.id, taker, x, o.qty, px, kMakerSide, o.owner});
                if (o.qty != 0) break;  // taker exhausted on a partial maker fill
                const std::uint32_t nx = o.next;
                if (o.registered) ids_.erase(o.id);
                free_node(i);
                --q->count;
                i = nx;
                if (i == kNil || qty == 0) break;
            }
            if (i == kNil) {
                *q = kEmptyQueue;
                level_emptied<kMakerBid>(b, px, far_idx);
            } else {
                q->head = i;
                pool_[i].prev = kNil;
            }
        }
        return qty;
    }

    template <class F>
    ExecResult place(OrderId id, Side side, Px px, Qty qty, F& on_fill, std::uint8_t owner, bool reg) noexcept {
        Qty rem;
        if (side == Side::Bid) {
            rem = match<true>(id, px, qty, on_fill);
            if (rem > 0) rest<true>(id, px, rem, owner, reg);
        } else {
            rem = match<false>(id, px, qty, on_fill);
            if (rem > 0) rest<false>(id, px, rem, owner, reg);
        }
        return {Status::Ok, qty - rem, rem};
    }

    template <bool IsBid>
    void rest(OrderId id, Px px, Qty qty, std::uint8_t owner, bool reg) noexcept {
        Book& b = IsBid ? bid_ : ask_;
        const std::uint32_t n = pool_.alloc();  // availability checked by the caller
        if (reg) ids_.insert(id, n);
        if (!base_valid_) [[unlikely]] {
            base_ = static_cast<std::int64_t>(px) - w_ / 2;
            base_valid_ = true;
        }
        const std::int64_t i = static_cast<std::int64_t>(px) - base_;
        Queue* q;
        if (static_cast<std::uint64_t>(i) < static_cast<std::uint64_t>(w_)) [[likely]] {
            const int ii = static_cast<int>(i);
            q = &b.lv[static_cast<std::size_t>(ii)];
            if (q->count == 0) {
                b.bits.set(ii);
                ++b.count;
                if (IsBid ? ii > b.best : ii < b.best) {
                    b.best = ii;
                    dirty_ = true;
                }
            }
        } else {
            q = far_get_or_create(b, px);
            dirty_ = true;
        }
        Node& o = pool_[n];
        o.id = id;
        o.qty = qty;
        o.px = px;
        o.next = kNil;
        o.prev = q->tail;
        o.side = IsBid ? Side::Bid : Side::Ask;
        o.owner = owner;
        o.registered = reg;
        o.pad = 0;
        if (q->tail != kNil)
            pool_[q->tail].next = n;
        else
            q->head = n;
        q->tail = n;
        ++q->count;
        q->qty += qty;
        if (owner) q->own_qty += qty;
    }

    template <bool IsBid>
    void level_emptied(Book& b, Px px, std::ptrdiff_t far_idx) noexcept {
        if (far_idx >= 0) [[unlikely]] {
            b.far.erase(b.far.begin() + far_idx);
            dirty_ = true;
            return;
        }
        const int i = static_cast<int>(static_cast<std::int64_t>(px) - base_);
        b.bits.clear(i);
        --b.count;
        if (i == b.best) {
            b.best = IsBid ? b.bits.highest_at_or_below(i - 1) : b.bits.lowest_at_or_above(i + 1);
            dirty_ = true;
        }
    }

    // Unlinks node n from its level (does not free it or touch the id map).
    void unlink_order(std::uint32_t n) noexcept;
    Queue& queue_of(const Node& o) noexcept;
    [[nodiscard]] const Queue* find_queue(Side side, Px px) const noexcept;
    Queue* far_get_or_create(Book& b, Px px) noexcept;
    void maybe_recenter() noexcept;
    void recenter_to(std::int64_t new_base) noexcept;
    void rebuild_side(Book& b, bool is_bid, std::int64_t new_base) noexcept;

    template <bool IsBid, class Fn>
    int walk_levels(Fn& fn) const {
        const Book& b = IsBid ? bid_ : ask_;
        const std::int64_t hi = base_ + w_;
        int c = 0;
        auto visit = [&](Px px, const Queue& q) {
            ++c;
            return fn(LevelView{px, q.qty, q.own_qty, q.count});
        };
        if constexpr (IsBid) {
            std::size_t j = b.far.size();
            for (; j > 0 && static_cast<std::int64_t>(b.far[j - 1].px) >= hi; --j)
                if (!visit(b.far[j - 1].px, b.far[j - 1].q)) return c;
            for (int i = b.best; i >= 0; i = b.bits.highest_at_or_below(i - 1))
                if (!visit(static_cast<Px>(base_ + i), b.lv[static_cast<std::size_t>(i)])) return c;
            for (; j > 0; --j)
                if (!visit(b.far[j - 1].px, b.far[j - 1].q)) return c;
        } else {
            std::size_t j = 0;
            const std::size_t f = b.far.size();
            for (; j < f && static_cast<std::int64_t>(b.far[j].px) < base_; ++j)
                if (!visit(b.far[j].px, b.far[j].q)) return c;
            for (int i = b.best; i < w_; i = b.bits.lowest_at_or_above(i + 1))
                if (!visit(static_cast<Px>(base_ + i), b.lv[static_cast<std::size_t>(i)])) return c;
            for (; j < f; ++j)
                if (!visit(b.far[j].px, b.far[j].q)) return c;
        }
        return c;
    }

    int w_;
    int margin_;
    std::int64_t base_ = 0;
    bool base_valid_ = false;
    bool dirty_ = false;  // best moved or far store touched since the last recenter check
    Book bid_;
    Book ask_;
    OrderPool<Node> pool_;
    IdMap ids_;
    std::vector<FarLevel> scratch_;
    EngineStats stats_;
};

// ---- small hot functions, inline because every replayed event runs them
inline Px MatchingEngine::best_bid() const noexcept {
    if (!bid_.far.empty()) {
        const Px f = bid_.far.back().px;
        if (bid_.best < 0 || static_cast<std::int64_t>(f) >= base_ + w_) return f;
    }
    return bid_.best >= 0 ? static_cast<Px>(base_ + bid_.best) : kNoBid;
}

inline Px MatchingEngine::best_ask() const noexcept {
    if (!ask_.far.empty()) {
        const Px f = ask_.far.front().px;
        if (ask_.best >= w_ || static_cast<std::int64_t>(f) < base_) return f;
    }
    return ask_.best < w_ ? static_cast<Px>(base_ + ask_.best) : kNoAsk;
}

inline const MatchingEngine::Queue* MatchingEngine::find_queue(Side side, Px px) const noexcept {
    if (!base_valid_) return nullptr;
    const Book& b = book(side);
    const std::int64_t i = static_cast<std::int64_t>(px) - base_;
    if (static_cast<std::uint64_t>(i) < static_cast<std::uint64_t>(w_)) {
        const Queue& q = b.lv[static_cast<std::size_t>(i)];
        return q.count ? &q : nullptr;
    }
    auto it = std::lower_bound(b.far.begin(), b.far.end(), px, [](const FarLevel& a, Px p) { return a.px < p; });
    return (it != b.far.end() && it->px == px) ? &it->q : nullptr;
}

inline Qty MatchingEngine::level_qty(Side side, Px px) const noexcept {
    const Queue* q = find_queue(side, px);
    return q ? q->qty : 0;
}
inline Qty MatchingEngine::level_own_qty(Side side, Px px) const noexcept {
    const Queue* q = find_queue(side, px);
    return q ? q->own_qty : 0;
}
inline MatchingEngine::Queue& MatchingEngine::queue_of(const Node& o) noexcept {
    Book& b = book(o.side);
    const std::int64_t i = static_cast<std::int64_t>(o.px) - base_;
    if (static_cast<std::uint64_t>(i) < static_cast<std::uint64_t>(w_)) return b.lv[static_cast<std::size_t>(i)];
    auto it = std::lower_bound(b.far.begin(), b.far.end(), o.px, [](const FarLevel& a, Px p) { return a.px < p; });
    return it->q;  // the order exists, so its level does
}

inline void MatchingEngine::unlink_order(std::uint32_t n) noexcept {
    const Node& o = pool_[n];
    Book& b = book(o.side);
    const std::int64_t i = static_cast<std::int64_t>(o.px) - base_;
    Queue* q;
    std::ptrdiff_t far_idx = -1;
    if (static_cast<std::uint64_t>(i) < static_cast<std::uint64_t>(w_)) [[likely]] {
        q = &b.lv[static_cast<std::size_t>(i)];
    } else {
        auto it = std::lower_bound(b.far.begin(), b.far.end(), o.px, [](const FarLevel& a, Px p) { return a.px < p; });
        far_idx = it - b.far.begin();
        q = &it->q;
    }
    if (o.prev != kNil)
        pool_[o.prev].next = o.next;
    else
        q->head = o.next;
    if (o.next != kNil)
        pool_[o.next].prev = o.prev;
    else
        q->tail = o.prev;
    --q->count;
    q->qty -= o.qty;
    if (o.owner) q->own_qty -= o.qty;
    if (q->count == 0) {
        *q = kEmptyQueue;
        if (o.side == Side::Bid)
            level_emptied<true>(b, o.px, far_idx);
        else
            level_emptied<false>(b, o.px, far_idx);
    }
}

// ============================================================================ v0
class RefMatchingEngine {
public:
    struct Config {
        std::size_t max_orders = std::size_t{1} << 20;
    };
    RefMatchingEngine() : RefMatchingEngine(Config{}) {}
    explicit RefMatchingEngine(const Config& cfg) : max_orders_(cfg.max_orders) {}

    template <class F = NoFill>
    ExecResult add_limit(OrderId id, Side side, Px px, Qty qty, F&& on_fill = F{},
                         std::uint8_t owner = kOwnerExchange) {
        if (qty <= 0) return reject(Status::InvalidQty);
        if (!valid_px(px)) return reject(Status::InvalidPrice);
        if (ids_.count(id)) return reject(Status::DuplicateId);
        if (ids_.size() >= max_orders_) return reject(Status::PoolFull);
        ++stats_.adds;
        return place(id, side, px, qty, on_fill, owner);
    }

    template <class F = NoFill>
    ExecResult add_market(OrderId taker, Side side, Qty qty, F&& on_fill = F{}) {
        if (qty <= 0) return reject(Status::InvalidQty);
        ++stats_.takers;
        const Qty rem = side == Side::Bid ? match<true>(taker, kNoAsk, qty, on_fill)
                                          : match<false>(taker, kNoBid, qty, on_fill);
        return {Status::Ok, qty - rem, rem};
    }

    template <class F = NoFill>
    ExecResult add_ioc(OrderId taker, Side side, Px px, Qty qty, F&& on_fill = F{}) {
        if (qty <= 0) return reject(Status::InvalidQty);
        if (!valid_px(px)) return reject(Status::InvalidPrice);
        ++stats_.takers;
        const Qty rem = side == Side::Bid ? match<true>(taker, px, qty, on_fill) : match<false>(taker, px, qty, on_fill);
        return {Status::Ok, qty - rem, rem};
    }

    Status add_before(OrderId id, OrderId before, Qty qty, std::uint8_t owner = kOwnerExchange) {
        if (qty <= 0) return reject(Status::InvalidQty).status;
        auto bt = ids_.find(before);
        if (bt == ids_.end()) return reject(Status::UnknownId).status;
        if (ids_.count(id)) return reject(Status::DuplicateId).status;
        if (ids_.size() >= max_orders_) return reject(Status::PoolFull).status;
        ++stats_.adds;
        const OrderList::iterator b = bt->second;
        Queue& q = (b->side == Side::Bid ? bids_ : asks_).find(b->px)->second;
        auto it = q.orders.insert(b, Order{id, qty, b->px, b->side, owner});
        q.qty += qty;
        if (owner) q.own_qty += qty;
        ids_.emplace(id, it);
        return Status::Ok;
    }

    Status cancel(OrderId id) {
        auto it = ids_.find(id);
        if (it == ids_.end()) return reject(Status::UnknownId).status;
        ++stats_.cancels;
        remove(it->second);
        ids_.erase(it);
        return Status::Ok;
    }

    template <class F = NoFill>
    ExecResult modify(OrderId id, Px px, Qty qty, F&& on_fill = F{}) {
        if (qty <= 0) return reject(Status::InvalidQty);
        if (!valid_px(px)) return reject(Status::InvalidPrice);
        auto it = ids_.find(id);
        if (it == ids_.end()) return reject(Status::UnknownId);
        ++stats_.modifies;
        Order& o = *it->second;
        if (px == o.px && qty <= o.qty) {
            const Qty d = o.qty - qty;
            Queue& q = (o.side == Side::Bid ? bids_ : asks_).find(o.px)->second;
            o.qty = qty;
            q.qty -= d;
            if (o.owner) q.own_qty -= d;
            return {Status::Ok, 0, qty};
        }
        const Side side = o.side;
        const std::uint8_t owner = o.owner;
        remove(it->second);
        ids_.erase(it);
        return place(id, side, px, qty, on_fill, owner);
    }

    void clear() {
        bids_.clear();
        asks_.clear();
        ids_.clear();
    }
    void reset_stats() { stats_ = EngineStats{}; }

    [[nodiscard]] Px best_bid() const { return bids_.empty() ? kNoBid : bids_.rbegin()->first; }
    [[nodiscard]] Px best_ask() const { return asks_.empty() ? kNoAsk : asks_.begin()->first; }
    [[nodiscard]] Qty level_qty(Side side, Px px) const {
        const Queue* q = find_queue(side, px);
        return q ? q->qty : 0;
    }
    [[nodiscard]] Qty level_own_qty(Side side, Px px) const {
        const Queue* q = find_queue(side, px);
        return q ? q->own_qty : 0;
    }
    [[nodiscard]] std::uint32_t level_order_count(Side side, Px px) const {
        const Queue* q = find_queue(side, px);
        return q ? static_cast<std::uint32_t>(q->orders.size()) : 0u;
    }
    [[nodiscard]] std::size_t order_count() const { return ids_.size(); }
    [[nodiscard]] std::size_t level_count(Side side) const { return (side == Side::Bid ? bids_ : asks_).size(); }
    [[nodiscard]] bool get(OrderId id, OrderInfo& out) const {
        auto it = ids_.find(id);
        if (it == ids_.end()) return false;
        const Order& o = *it->second;
        out = OrderInfo{o.id, o.qty, o.px, o.side, o.owner};
        return true;
    }
    [[nodiscard]] const EngineStats& stats() const { return stats_; }

    template <class Fn>
    int for_each_level(Side side, Fn&& fn) const {
        int c = 0;
        auto visit = [&](const auto& kv) {
            ++c;
            return fn(LevelView{kv.first, kv.second.qty, kv.second.own_qty,
                                static_cast<std::uint32_t>(kv.second.orders.size())});
        };
        if (side == Side::Bid) {
            for (auto it = bids_.rbegin(); it != bids_.rend(); ++it)
                if (!visit(*it)) break;
        } else {
            for (auto it = asks_.begin(); it != asks_.end(); ++it)
                if (!visit(*it)) break;
        }
        return c;
    }
    template <class Fn>
    void for_each_order(Side side, Px px, Fn&& fn) const {
        const Queue* q = find_queue(side, px);
        if (!q) return;
        for (const Order& o : q->orders)
            if (!fn(OrderInfo{o.id, o.qty, o.px, o.side, o.owner})) return;
    }
    template <class Fn>
    void for_each_order_rev(Side side, Px px, Fn&& fn) const {
        const Queue* q = find_queue(side, px);
        if (!q) return;
        for (auto it = q->orders.rbegin(); it != q->orders.rend(); ++it)
            if (!fn(OrderInfo{it->id, it->qty, it->px, it->side, it->owner})) return;
    }

private:
    struct Order {
        OrderId id;
        Qty qty;
        Px px;
        Side side;
        std::uint8_t owner;
    };
    using OrderList = std::list<Order>;
    struct Queue {
        OrderList orders;
        Qty qty = 0;
        Qty own_qty = 0;
    };
    using Side_ = std::map<Px, Queue>;

    ExecResult reject(Status s) {
        ++stats_.rejects;
        return {s, 0, 0};
    }
    [[nodiscard]] const Queue* find_queue(Side side, Px px) const {
        const Side_& m = side == Side::Bid ? bids_ : asks_;
        auto it = m.find(px);
        return it == m.end() ? nullptr : &it->second;
    }

    template <bool TakerBuy, class F>
    Qty match(OrderId taker, Px limit, Qty qty, F& on_fill) {
        Side_& m = TakerBuy ? asks_ : bids_;
        constexpr Side kMakerSide = TakerBuy ? Side::Ask : Side::Bid;
        while (qty > 0 && !m.empty()) {
            auto it = TakerBuy ? m.begin() : std::prev(m.end());
            const Px px = it->first;
            if (TakerBuy ? px > limit : px < limit) break;
            Queue& q = it->second;
            while (qty > 0 && !q.orders.empty()) {
                Order& o = q.orders.front();
                const Qty x = std::min(o.qty, qty);
                o.qty -= x;
                q.qty -= x;
                if (o.owner) q.own_qty -= x;
                qty -= x;
                ++stats_.fills;
                on_fill(Fill{o.id, taker, x, o.qty, px, kMakerSide, o.owner});
                if (o.qty == 0) {
                    ids_.erase(o.id);
                    q.orders.pop_front();
                }
            }
            if (q.orders.empty()) m.erase(it);
        }
        return qty;
    }

    template <class F>
    ExecResult place(OrderId id, Side side, Px px, Qty qty, F& on_fill, std::uint8_t owner) {
        const Qty rem = side == Side::Bid ? match<true>(id, px, qty, on_fill) : match<false>(id, px, qty, on_fill);
        if (rem > 0) {
            Queue& q = (side == Side::Bid ? bids_ : asks_)[px];
            q.orders.push_back(Order{id, rem, px, side, owner});
            q.qty += rem;
            if (owner) q.own_qty += rem;
            ids_.emplace(id, std::prev(q.orders.end()));
        }
        return {Status::Ok, qty - rem, rem};
    }

    void remove(OrderList::iterator oit) {
        Side_& m = oit->side == Side::Bid ? bids_ : asks_;
        auto lit = m.find(oit->px);
        Queue& q = lit->second;
        q.qty -= oit->qty;
        if (oit->owner) q.own_qty -= oit->qty;
        q.orders.erase(oit);
        if (q.orders.empty()) m.erase(lit);
    }

    Side_ bids_;
    Side_ asks_;
    std::unordered_map<OrderId, OrderList::iterator> ids_;
    std::size_t max_orders_;
    EngineStats stats_;
};

// ====================================================================== interface
template <class E>
concept MatchingEngineApi = requires(E& e, const E& ce, OrderId id, Side s, Px px, Qty q, OrderInfo& oi) {
    { e.add_limit(id, s, px, q) } -> std::same_as<ExecResult>;
    { e.add_limit(id, s, px, q, NoFill{}, kOwnerSelf) } -> std::same_as<ExecResult>;
    { e.add_market(id, s, q) } -> std::same_as<ExecResult>;
    { e.add_ioc(id, s, px, q) } -> std::same_as<ExecResult>;
    { e.add_before(id, id, q, kOwnerSelf) } -> std::same_as<Status>;
    { e.cancel(id) } -> std::same_as<Status>;
    { e.modify(id, px, q) } -> std::same_as<ExecResult>;
    { e.clear() };
    { ce.best_bid() } -> std::same_as<Px>;
    { ce.best_ask() } -> std::same_as<Px>;
    { ce.level_qty(s, px) } -> std::same_as<Qty>;
    { ce.level_own_qty(s, px) } -> std::same_as<Qty>;
    { ce.level_order_count(s, px) } -> std::same_as<std::uint32_t>;
    { ce.order_count() } -> std::same_as<std::size_t>;
    { ce.level_count(s) } -> std::same_as<std::size_t>;
    { ce.get(id, oi) } -> std::same_as<bool>;
    { ce.stats() } -> std::same_as<const EngineStats&>;
};
static_assert(MatchingEngineApi<MatchingEngine>);
static_assert(MatchingEngineApi<RefMatchingEngine>);

// Applies one recorded/synthetic op to any engine.
template <MatchingEngineApi E, class F = NoFill>
ExecResult apply_op(E& e, const MeOp& op, F&& on_fill = F{}) {
    switch (op.type) {
        case OpType::Add: return e.add_limit(op.id, op.side, op.px, op.qty, on_fill, op.owner);
        case OpType::Cancel: return ExecResult{e.cancel(op.id), 0, 0};
        case OpType::Modify: return e.modify(op.id, op.px, op.qty, on_fill);
        case OpType::Market: return e.add_market(op.id, op.side, op.qty, on_fill);
        case OpType::Ioc: return e.add_ioc(op.id, op.side, op.px, op.qty, on_fill);
        case OpType::AddBefore: {
            const Status st = e.add_before(op.id, op.ref, op.qty, op.owner);
            return ExecResult{st, 0, st == Status::Ok ? op.qty : 0};
        }
    }
    return ExecResult{Status::InvalidQty, 0, 0};
}

// Depth snapshot (best n levels) for any engine.
template <MatchingEngineApi E>
int engine_levels(const E& e, Side side, int n, Level* out) {
    int k = 0;
    if (n <= 0) return 0;
    e.for_each_level(side, [&](const LevelView& lv) {
        out[k++] = Level{lv.px, lv.qty};
        return k < n;
    });
    return k;
}

}  // namespace mmsim
