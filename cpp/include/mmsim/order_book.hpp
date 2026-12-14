#pragma once
// L2 order book (SPEC §4, order_book).
//
// Design
// ------
// * Dense ladder: per side, an array of Qty indexed by (price_ticks - base) over a
//   window of W ticks (default 32768, a multiple of 4096) shared by both sides.
//   Updating a level inside the window is O(1).
// * Two-level occupancy bitmap per side (one bit per tick, one summary bit per 64-tick
//   word). Finding the next non-empty level after the best one empties is a
//   count-leading/trailing-zeros on at most a few words: O(W / 4096) worst case,
//   O(1) in practice.
// * Best bid/ask ladder indices are maintained incrementally on every update.
// * Far levels (outside the window) live in a sorted flat vector per side (std::vector
//   of Level, ascending price, capacity reserved up front). Update is O(log F) search +
//   O(F) memmove for inserts/erases; F is small (levels far from mid are rare and
//   rarely touched). A flat vector instead of std::map means no per-update node
//   allocation once capacity is reached.
// * Recentering: after each non-snapshot book event (and at the end of a snapshot
//   batch) the book checks whether the best bid or best ask lies outside the inner
//   part of the window [base + W/8, base + 7W/8). If so, the window is re-centred on
//   the mid: all levels are rebuilt into ladder/far storage in O(W/64 + L). This is
//   rare and counted in stats().recenters.
// * Snapshot semantics (Tardis): a book row flagged kSnapshot that follows a
//   non-snapshot book row (or arrives first) clears the book; consecutive snapshot rows
//   build it. Trade rows never touch the book nor the snapshot state.
//
// Hot path (apply): no heap allocation in steady state, no exceptions, no virtual calls.

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <map>
#include <span>
#include <vector>

#include "mmsim/types.hpp"

namespace mmsim {

struct BookStats {
    std::uint64_t book_events = 0;
    std::uint64_t trade_events = 0;
    std::uint64_t snapshot_rows = 0;
    std::uint64_t snapshot_blocks = 0;   // book cleared by a new snapshot block (incl. the first)
    std::uint64_t deletes_missing = 0;   // qty 0 for a level that does not exist
    std::uint64_t invalid_events = 0;    // negative qty or unknown side/type (ignored)
    std::uint64_t recenters = 0;         // OrderBook only
    std::uint64_t far_updates = 0;       // OrderBook only: updates that hit the far store
};

class OrderBook {
public:
    // 2^21 ticks: BTCUSDT (0.1) +-$104k, ETHUSDT (0.01) +-$10.4k around mid. Binance
    // diff streams update the full depth (levels tens of $k from mid), so a narrow window
    // pushes ~6% of updates into the far store (see docs). 2 x 16 MiB of qty + 2 x 256 KiB
    // of bitmap; only touched cache lines matter for speed.
    static constexpr int kDefaultWindow = 1 << 21;

    explicit OrderBook(int window_ticks = kDefaultWindow, std::size_t far_reserve = 4096);

    // Book-event application with snapshot semantics. Trades only bump stats.
    void apply(const Event& e) noexcept;
    void apply(std::span<const Event> events) noexcept;

    // Raw level update without snapshot logic (qty 0 deletes). Recenters if needed.
    void set_level(Side side, Px px, Qty qty) noexcept;

    // Empties the book (keeps stats and the snapshot state machine).
    void clear() noexcept;
    // Empties the book and resets snapshot state and stats (for a new day).
    void reset() noexcept;

    [[nodiscard]] Px best_bid() const noexcept;  // kNoBid if empty
    [[nodiscard]] Px best_ask() const noexcept;  // kNoAsk if empty
    [[nodiscard]] Qty best_bid_qty() const noexcept { return qty_at(Side::Bid, best_bid()); }
    [[nodiscard]] Qty best_ask_qty() const noexcept { return qty_at(Side::Ask, best_ask()); }
    [[nodiscard]] Qty qty_at(Side side, Px px) const noexcept;
    [[nodiscard]] std::size_t level_count(Side side) const noexcept;
    [[nodiscard]] bool empty(Side side) const noexcept { return level_count(side) == 0; }
    // Levels currently held in the far store (outside the dense window).
    [[nodiscard]] std::size_t far_level_count(Side side) const noexcept {
        return (side == Side::Bid ? bid_ : ask_).far.size();
    }
    // Both sides non-empty and best_bid >= best_ask.
    [[nodiscard]] bool crossed() const noexcept;

    // Writes up to n best levels of a side, best first. Returns the number written.
    int levels(Side side, int n, Level* out) const noexcept;
    // Sum of qty over the best n levels of a side.
    [[nodiscard]] Qty depth_qty(Side side, int n) const noexcept;

    // Mid and microprice in ticks; NaN if either side is empty.
    [[nodiscard]] double mid() const noexcept;
    [[nodiscard]] double microprice() const noexcept;
    [[nodiscard]] Px spread() const noexcept;  // ticks; 0 if either side empty

    [[nodiscard]] const BookStats& stats() const noexcept { return stats_; }
    [[nodiscard]] bool in_snapshot() const noexcept { return in_snapshot_; }
    [[nodiscard]] std::int64_t window_base() const noexcept { return base_; }
    [[nodiscard]] int window_size() const noexcept { return w_; }

private:
    struct Ladder {
        std::vector<Qty> qty;
        std::vector<std::uint64_t> bits;     // 1 bit per tick
        std::vector<std::uint64_t> summary;  // 1 bit per bits-word
        std::vector<Level> far;              // ascending px, outside [base, base + W)
        int count = 0;                       // non-empty ladder levels
        int best = 0;                        // bid: highest idx or -1; ask: lowest idx or W

        void set_bit(int i) noexcept;
        void clear_bit(int i) noexcept;
        [[nodiscard]] int highest_at_or_below(int i) const noexcept;        // -1 if none
        [[nodiscard]] int lowest_at_or_above(int i, int w) const noexcept;  // w if none
        void clear_ladder() noexcept;
    };

    // Returns true if the update may require a recenter check (best index changed,
    // far store touched, or the window base was (re)initialised).
    template <bool IsBid>
    bool set_impl(Px px, Qty qty) noexcept;
    template <bool IsBid>
    void far_set(Px px, Qty qty) noexcept;
    // Visits up to n levels best-first, calling fn(Level). Returns the number visited.
    template <bool IsBid, class Fn>
    int walk(int n, Fn&& fn) const noexcept;
    void maybe_recenter() noexcept;
    void recenter_to(std::int64_t new_base) noexcept;
    void rebuild_side(Ladder& l, bool is_bid, std::int64_t new_base) noexcept;

    int w_;
    int margin_;
    std::int64_t base_ = 0;
    bool base_valid_ = false;
    bool in_snapshot_ = false;
    Ladder bid_;
    Ladder ask_;
    std::vector<Level> scratch_;  // used by recentering only
    BookStats stats_;
};

// Naive reference book: one std::map per side. Same apply() semantics as OrderBook
// (snapshot handling, delete-missing and invalid-event counting). Used only as the
// test/validation oracle and as the "before" benchmark.
class RefBook {
public:
    void apply(const Event& e);
    void set_level(Side side, Px px, Qty qty);
    void clear();
    void reset();

    [[nodiscard]] Px best_bid() const;
    [[nodiscard]] Px best_ask() const;
    [[nodiscard]] Qty qty_at(Side side, Px px) const;
    [[nodiscard]] std::size_t level_count(Side side) const;
    [[nodiscard]] bool crossed() const;
    int levels(Side side, int n, Level* out) const;
    [[nodiscard]] Qty depth_qty(Side side, int n) const;
    [[nodiscard]] double mid() const;
    [[nodiscard]] double microprice() const;
    [[nodiscard]] const BookStats& stats() const { return stats_; }

private:
    std::map<Px, Qty> bids_;  // ascending; best = rbegin()
    std::map<Px, Qty> asks_;  // ascending; best = begin()
    bool in_snapshot_ = false;
    BookStats stats_;
};

}  // namespace mmsim
