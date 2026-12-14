#include "mmsim/order_book.hpp"

#include <algorithm>
#include <bit>
#include <limits>

namespace mmsim {

namespace {
constexpr int kSummaryTicks = 64 * 64;  // ticks covered by one summary word

constexpr std::uint64_t bit(int i) noexcept { return std::uint64_t{1} << i; }
// Mask of bits [0, i] (inclusive), 0 <= i < 64.
constexpr std::uint64_t mask_upto(int i) noexcept { return i == 63 ? ~std::uint64_t{0} : bit(i + 1) - 1; }
// Mask of bits [i, 63], 0 <= i < 64.
constexpr std::uint64_t mask_from(int i) noexcept { return ~std::uint64_t{0} << i; }

int round_window(int w) noexcept {
    if (w < kSummaryTicks) w = kSummaryTicks;
    if (w > (1 << 28)) w = 1 << 28;
    return (w + kSummaryTicks - 1) / kSummaryTicks * kSummaryTicks;
}

constexpr bool valid_side(std::uint8_t s) noexcept { return s <= 1; }
}  // namespace

// ------------------------------------------------------------------------- Ladder
void OrderBook::Ladder::set_bit(int i) noexcept {
    const int w = i >> 6;
    bits[static_cast<std::size_t>(w)] |= bit(i & 63);
    summary[static_cast<std::size_t>(w >> 6)] |= bit(w & 63);
}

void OrderBook::Ladder::clear_bit(int i) noexcept {
    const int w = i >> 6;
    std::uint64_t& word = bits[static_cast<std::size_t>(w)];
    word &= ~bit(i & 63);
    if (word == 0) summary[static_cast<std::size_t>(w >> 6)] &= ~bit(w & 63);
}

int OrderBook::Ladder::highest_at_or_below(int i) const noexcept {
    if (i < 0) return -1;
    int w = i >> 6;
    const std::uint64_t m = bits[static_cast<std::size_t>(w)] & mask_upto(i & 63);
    if (m) return (w << 6) + 63 - std::countl_zero(m);
    if (w == 0) return -1;
    --w;  // highest non-empty word at or below w
    int s = w >> 6;
    std::uint64_t sm = summary[static_cast<std::size_t>(s)] & mask_upto(w & 63);
    for (;;) {
        if (sm) {
            const int word = (s << 6) + 63 - std::countl_zero(sm);
            return (word << 6) + 63 - std::countl_zero(bits[static_cast<std::size_t>(word)]);
        }
        if (s == 0) return -1;
        --s;
        sm = summary[static_cast<std::size_t>(s)];
    }
}

int OrderBook::Ladder::lowest_at_or_above(int i, int wsize) const noexcept {
    if (i >= wsize) return wsize;
    int w = i >> 6;
    const std::uint64_t m = bits[static_cast<std::size_t>(w)] & mask_from(i & 63);
    if (m) return (w << 6) + std::countr_zero(m);
    const int nwords = wsize >> 6;
    if (w + 1 >= nwords) return wsize;
    ++w;
    int s = w >> 6;
    const int nsum = static_cast<int>(summary.size());
    std::uint64_t sm = summary[static_cast<std::size_t>(s)] & mask_from(w & 63);
    for (;;) {
        if (sm) {
            const int word = (s << 6) + std::countr_zero(sm);
            return (word << 6) + std::countr_zero(bits[static_cast<std::size_t>(word)]);
        }
        if (++s >= nsum) return wsize;
        sm = summary[static_cast<std::size_t>(s)];
    }
}

void OrderBook::Ladder::clear_ladder() noexcept {
    // O(W/64 + levels): only touch set slots.
    for (std::size_t w = 0; w < bits.size(); ++w) {
        std::uint64_t word = bits[w];
        while (word) {
            const int b = std::countr_zero(word);
            qty[(w << 6) + static_cast<std::size_t>(b)] = 0;
            word &= word - 1;
        }
        bits[w] = 0;
    }
    std::fill(summary.begin(), summary.end(), 0);
    count = 0;
}

// ---------------------------------------------------------------------- OrderBook
OrderBook::OrderBook(int window_ticks, std::size_t far_reserve)
    : w_(round_window(window_ticks)), margin_(w_ / 8) {
    for (Ladder* l : {&bid_, &ask_}) {
        l->qty.assign(static_cast<std::size_t>(w_), 0);
        l->bits.assign(static_cast<std::size_t>(w_ / 64), 0);
        l->summary.assign(static_cast<std::size_t>(w_ / kSummaryTicks), 0);
        l->far.reserve(far_reserve);
    }
    bid_.best = -1;
    ask_.best = w_;
    scratch_.reserve(far_reserve);
}

void OrderBook::clear() noexcept {
    bid_.clear_ladder();
    ask_.clear_ladder();
    bid_.far.clear();
    ask_.far.clear();
    bid_.best = -1;
    ask_.best = w_;
    base_valid_ = false;
}

void OrderBook::reset() noexcept {
    clear();
    in_snapshot_ = false;
    stats_ = BookStats{};
}

template <bool IsBid>
void OrderBook::far_set(Px px, Qty qty) noexcept {
    Ladder& l = IsBid ? bid_ : ask_;
    ++stats_.far_updates;
    auto it = std::lower_bound(l.far.begin(), l.far.end(), px,
                               [](const Level& a, Px p) { return a.px < p; });
    const bool found = it != l.far.end() && it->px == px;
    if (qty == 0) {
        if (found)
            l.far.erase(it);
        else
            ++stats_.deletes_missing;
    } else if (found) {
        it->qty = qty;
    } else {
        l.far.insert(it, Level{px, qty});  // may allocate only when capacity is exceeded
    }
}

template <bool IsBid>
bool OrderBook::set_impl(Px px, Qty qty) noexcept {
    if (qty < 0) {
        ++stats_.invalid_events;
        return false;
    }
    if (!base_valid_) {
        if (qty == 0) {  // delete on an empty book
            ++stats_.deletes_missing;
            return false;
        }
        base_ = static_cast<std::int64_t>(px) - w_ / 2;
        base_valid_ = true;
    }
    Ladder& l = IsBid ? bid_ : ask_;
    const std::int64_t i64 = static_cast<std::int64_t>(px) - base_;
    if (static_cast<std::uint64_t>(i64) >= static_cast<std::uint64_t>(w_)) {
        far_set<IsBid>(px, qty);
        return true;
    }
    const int i = static_cast<int>(i64);
    Qty& slot = l.qty[static_cast<std::size_t>(i)];
    if (qty != 0) {
        bool moved = false;
        if (slot == 0) {
            l.set_bit(i);
            ++l.count;
            if constexpr (IsBid) {
                moved = i > l.best;
            } else {
                moved = i < l.best;
            }
            if (moved) l.best = i;
        }
        slot = qty;
        return moved;
    }
    if (slot == 0) {
        ++stats_.deletes_missing;
        return false;
    }
    slot = 0;
    l.clear_bit(i);
    --l.count;
    if (i != l.best) return false;
    if constexpr (IsBid)
        l.best = l.highest_at_or_below(i - 1);
    else
        l.best = l.lowest_at_or_above(i + 1, w_);
    return true;
}

void OrderBook::set_level(Side side, Px px, Qty qty) noexcept {
    if (side == Side::Bid)
        set_impl<true>(px, qty);
    else
        set_impl<false>(px, qty);
    maybe_recenter();
}

void OrderBook::apply(const Event& e) noexcept {
    if (e.type != static_cast<std::uint8_t>(EventType::Book)) {
        if (e.type == static_cast<std::uint8_t>(EventType::Trade))
            ++stats_.trade_events;
        else
            ++stats_.invalid_events;
        return;
    }
    ++stats_.book_events;
    bool check = false;
    if (e.flags & kSnapshot) {
        if (!in_snapshot_) {
            clear();
            in_snapshot_ = true;
            ++stats_.snapshot_blocks;
        }
        ++stats_.snapshot_rows;
    } else if (in_snapshot_) {
        in_snapshot_ = false;
        check = true;  // block ended without a batch-end flag
    }
    if (!valid_side(e.side)) {
        ++stats_.invalid_events;
        if (check) maybe_recenter();
        return;
    }
    if (e.side == 0)
        check |= set_impl<true>(e.price_ticks, e.qty_lots);
    else
        check |= set_impl<false>(e.price_ticks, e.qty_lots);
    // Inside a snapshot block, only re-centre at batch ends (rows may arrive far-first).
    if (in_snapshot_) check = (e.flags & kBatchLast) != 0;
    if (check) maybe_recenter();
}

void OrderBook::apply(std::span<const Event> events) noexcept {
    for (const Event& e : events) apply(e);
}

Px OrderBook::best_bid() const noexcept {
    if (!bid_.far.empty()) {
        const Px f = bid_.far.back().px;
        if (bid_.best < 0 || static_cast<std::int64_t>(f) >= base_ + w_) return f;
    }
    return bid_.best >= 0 ? static_cast<Px>(base_ + bid_.best) : kNoBid;
}

Px OrderBook::best_ask() const noexcept {
    if (!ask_.far.empty()) {
        const Px f = ask_.far.front().px;
        if (ask_.best >= w_ || static_cast<std::int64_t>(f) < base_) return f;
    }
    return ask_.best < w_ ? static_cast<Px>(base_ + ask_.best) : kNoAsk;
}

Qty OrderBook::qty_at(Side side, Px px) const noexcept {
    if (!base_valid_) return 0;
    const Ladder& l = side == Side::Bid ? bid_ : ask_;
    const std::int64_t i = static_cast<std::int64_t>(px) - base_;
    if (static_cast<std::uint64_t>(i) < static_cast<std::uint64_t>(w_)) return l.qty[static_cast<std::size_t>(i)];
    auto it = std::lower_bound(l.far.begin(), l.far.end(), px, [](const Level& a, Px p) { return a.px < p; });
    return (it != l.far.end() && it->px == px) ? it->qty : 0;
}

std::size_t OrderBook::level_count(Side side) const noexcept {
    const Ladder& l = side == Side::Bid ? bid_ : ask_;
    return static_cast<std::size_t>(l.count) + l.far.size();
}

bool OrderBook::crossed() const noexcept {
    const Px b = best_bid(), a = best_ask();
    return b != kNoBid && a != kNoAsk && b >= a;
}

template <bool IsBid, class Fn>
int OrderBook::walk(int n, Fn&& fn) const noexcept {
    const Ladder& l = IsBid ? bid_ : ask_;
    const std::int64_t hi = base_ + w_;
    int c = 0;
    if constexpr (IsBid) {
        // far levels above the window (abnormal), then the ladder, then far below.
        std::size_t j = l.far.size();
        for (; c < n && j > 0 && static_cast<std::int64_t>(l.far[j - 1].px) >= hi; ++c) fn(l.far[--j]);
        for (int i = l.best; c < n && i >= 0; i = l.highest_at_or_below(i - 1), ++c)
            fn(Level{static_cast<Px>(base_ + i), l.qty[static_cast<std::size_t>(i)]});
        for (; c < n && j > 0; ++c) fn(l.far[--j]);
    } else {
        std::size_t j = 0;
        const std::size_t f = l.far.size();
        for (; c < n && j < f && static_cast<std::int64_t>(l.far[j].px) < base_; ++c) fn(l.far[j++]);
        for (int i = l.best; c < n && i < w_; i = l.lowest_at_or_above(i + 1, w_), ++c)
            fn(Level{static_cast<Px>(base_ + i), l.qty[static_cast<std::size_t>(i)]});
        for (; c < n && j < f; ++c) fn(l.far[j++]);
    }
    return c;
}

int OrderBook::levels(Side side, int n, Level* out) const noexcept {
    if (n <= 0) return 0;
    Level* p = out;
    auto put = [&p](const Level& lv) { *p++ = lv; };
    return side == Side::Bid ? walk<true>(n, put) : walk<false>(n, put);
}

Qty OrderBook::depth_qty(Side side, int n) const noexcept {
    if (n <= 0) return 0;
    Qty s = 0;
    auto add = [&s](const Level& lv) { s += lv.qty; };
    if (side == Side::Bid)
        walk<true>(n, add);
    else
        walk<false>(n, add);
    return s;
}

double OrderBook::mid() const noexcept {
    const Px b = best_bid(), a = best_ask();
    if (b == kNoBid || a == kNoAsk) return std::numeric_limits<double>::quiet_NaN();
    return 0.5 * (static_cast<double>(b) + static_cast<double>(a));
}

double OrderBook::microprice() const noexcept {
    const Px b = best_bid(), a = best_ask();
    if (b == kNoBid || a == kNoAsk) return std::numeric_limits<double>::quiet_NaN();
    const double qb = static_cast<double>(qty_at(Side::Bid, b));
    const double qa = static_cast<double>(qty_at(Side::Ask, a));
    return (static_cast<double>(b) * qa + static_cast<double>(a) * qb) / (qb + qa);
}

Px OrderBook::spread() const noexcept {
    const Px b = best_bid(), a = best_ask();
    if (b == kNoBid || a == kNoAsk) return 0;
    return static_cast<Px>(static_cast<std::int64_t>(a) - b);
}

void OrderBook::maybe_recenter() noexcept {
    if (!base_valid_) return;
    // Fast path: both ladder bests are inside the inner window and nothing in the far
    // store is better than them.
    const int lo = margin_, hi = w_ - margin_;
    const bool bid_ok = (bid_.best < 0 && bid_.far.empty()) ||
                        (bid_.best >= lo && bid_.best < hi &&
                         (bid_.far.empty() || static_cast<std::int64_t>(bid_.far.back().px) < base_));
    const bool ask_ok = (ask_.best >= w_ && ask_.far.empty()) ||
                        (ask_.best >= lo && ask_.best < hi &&
                         (ask_.far.empty() || static_cast<std::int64_t>(ask_.far.front().px) >= base_ + w_));
    if (bid_ok && ask_ok) return;

    const Px b = best_bid(), a = best_ask();
    std::int64_t center;
    if (b != kNoBid && a != kNoAsk)
        center = (static_cast<std::int64_t>(b) + static_cast<std::int64_t>(a)) / 2;
    else if (b != kNoBid)
        center = b;
    else if (a != kNoAsk)
        center = a;
    else
        return;  // empty book
    const std::int64_t nb = center - w_ / 2;
    const std::int64_t d = nb > base_ ? nb - base_ : base_ - nb;
    // Hysteresis: if the spread is wider than the inner window the bests can never both
    // be inside; only move when the centre has moved materially.
    if (d < margin_ / 2) return;
    recenter_to(nb);
}

void OrderBook::rebuild_side(Ladder& l, bool is_bid, std::int64_t new_base) noexcept {
    // Gather all levels in ascending price order: far below, ladder, far above.
    scratch_.clear();
    std::size_t j = 0;
    const std::size_t f = l.far.size();
    while (j < f && static_cast<std::int64_t>(l.far[j].px) < base_) scratch_.push_back(l.far[j++]);
    for (std::size_t w = 0; w < l.bits.size(); ++w) {
        std::uint64_t word = l.bits[w];
        while (word) {
            const std::size_t i = (w << 6) + static_cast<std::size_t>(std::countr_zero(word));
            scratch_.push_back(Level{static_cast<Px>(base_ + static_cast<std::int64_t>(i)), l.qty[i]});
            word &= word - 1;
        }
    }
    while (j < f) scratch_.push_back(l.far[j++]);

    l.clear_ladder();
    l.far.clear();
    for (const Level& lv : scratch_) {
        const std::int64_t i = static_cast<std::int64_t>(lv.px) - new_base;
        if (static_cast<std::uint64_t>(i) < static_cast<std::uint64_t>(w_)) {
            l.qty[static_cast<std::size_t>(i)] = lv.qty;
            l.set_bit(static_cast<int>(i));
            ++l.count;
        } else {
            l.far.push_back(lv);  // ascending order is preserved
        }
    }
    l.best = is_bid ? l.highest_at_or_below(w_ - 1) : l.lowest_at_or_above(0, w_);
}

void OrderBook::recenter_to(std::int64_t new_base) noexcept {
    rebuild_side(bid_, true, new_base);
    rebuild_side(ask_, false, new_base);
    base_ = new_base;
    ++stats_.recenters;
}

// ------------------------------------------------------------------------ RefBook
void RefBook::clear() {
    bids_.clear();
    asks_.clear();
}

void RefBook::reset() {
    clear();
    in_snapshot_ = false;
    stats_ = BookStats{};
}

void RefBook::set_level(Side side, Px px, Qty qty) {
    if (qty < 0) {
        ++stats_.invalid_events;
        return;
    }
    auto& m = side == Side::Bid ? bids_ : asks_;
    if (qty == 0) {
        if (m.erase(px) == 0) ++stats_.deletes_missing;
    } else {
        m[px] = qty;
    }
}

void RefBook::apply(const Event& e) {
    if (e.type != static_cast<std::uint8_t>(EventType::Book)) {
        if (e.type == static_cast<std::uint8_t>(EventType::Trade))
            ++stats_.trade_events;
        else
            ++stats_.invalid_events;
        return;
    }
    ++stats_.book_events;
    if (e.flags & kSnapshot) {
        if (!in_snapshot_) {
            clear();
            in_snapshot_ = true;
            ++stats_.snapshot_blocks;
        }
        ++stats_.snapshot_rows;
    } else {
        in_snapshot_ = false;
    }
    if (!valid_side(e.side)) {
        ++stats_.invalid_events;
        return;
    }
    set_level(static_cast<Side>(e.side), e.price_ticks, e.qty_lots);
}

Px RefBook::best_bid() const { return bids_.empty() ? kNoBid : bids_.rbegin()->first; }
Px RefBook::best_ask() const { return asks_.empty() ? kNoAsk : asks_.begin()->first; }

Qty RefBook::qty_at(Side side, Px px) const {
    const auto& m = side == Side::Bid ? bids_ : asks_;
    auto it = m.find(px);
    return it == m.end() ? 0 : it->second;
}

std::size_t RefBook::level_count(Side side) const { return side == Side::Bid ? bids_.size() : asks_.size(); }

bool RefBook::crossed() const {
    return !bids_.empty() && !asks_.empty() && best_bid() >= best_ask();
}

int RefBook::levels(Side side, int n, Level* out) const {
    int c = 0;
    if (side == Side::Bid) {
        for (auto it = bids_.rbegin(); it != bids_.rend() && c < n; ++it) out[c++] = Level{it->first, it->second};
    } else {
        for (auto it = asks_.begin(); it != asks_.end() && c < n; ++it) out[c++] = Level{it->first, it->second};
    }
    return c;
}

Qty RefBook::depth_qty(Side side, int n) const {
    std::vector<Level> buf(static_cast<std::size_t>(std::max(n, 0)));
    const int c = levels(side, n, buf.data());
    Qty s = 0;
    for (int k = 0; k < c; ++k) s += buf[static_cast<std::size_t>(k)].qty;
    return s;
}

double RefBook::mid() const {
    if (bids_.empty() || asks_.empty()) return std::numeric_limits<double>::quiet_NaN();
    return 0.5 * (static_cast<double>(best_bid()) + static_cast<double>(best_ask()));
}

double RefBook::microprice() const {
    if (bids_.empty() || asks_.empty()) return std::numeric_limits<double>::quiet_NaN();
    const double b = best_bid(), a = best_ask();
    const double qb = static_cast<double>(bids_.rbegin()->second);
    const double qa = static_cast<double>(asks_.begin()->second);
    return (b * qa + a * qb) / (qb + qa);
}

}  // namespace mmsim
