#pragma once
// Portable event source for the day loop: a day arrives as consecutive chunks in file
// order, so a replay needs one chunk in memory, not the whole day. Nothing here does I/O;
// the native app reads the .evt file (cpp/apps/evt_stream.hpp), and SpanSource wraps a
// buffer that is already in memory (tests, browser build).
//
// Chunk boundaries carry no meaning. for_each_trades_first joins an equal-local_ts group
// that a boundary splits, and DayScanner keeps its state across chunks.
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "mmsim/types.hpp"

namespace mmsim {

class EventSource {
public:
    virtual ~EventSource() = default;
    // Back to the first event.
    virtual void rewind() = 0;
    // The next events, valid until the next call. Empty = end of the day (or a read error,
    // which the implementation reports; the caller compares the event count with the scan).
    virtual std::span<const Event> next_chunk() = 0;
};

// chunk = 0 hands out the whole buffer at once.
class SpanSource final : public EventSource {
public:
    explicit SpanSource(std::span<const Event> ev, std::size_t chunk = 0) noexcept
        : ev_(ev), chunk_(chunk == 0 ? ev.size() : chunk) {}
    void rewind() override { pos_ = 0; }
    std::span<const Event> next_chunk() override {
        const auto s = ev_.subspan(pos_, chunk_ < ev_.size() - pos_ ? chunk_ : ev_.size() - pos_);
        pos_ += s.size();
        return s;
    }

private:
    std::span<const Event> ev_;
    std::size_t chunk_, pos_ = 0;
};

// A reconnect gap (A1-S4): events with begin_excl < local_ts <= end_incl.
struct GapRange {
    Ts begin_excl;  // local_ts of the last non-snapshot book row before the snapshot
    Ts end_incl;    // local_ts of the last row of the snapshot block
    friend constexpr bool operator==(const GapRange&, const GapRange&) = default;
};

// What the day loop must know before the first event. A gap is found from the snapshot that
// ends it, and quoting stops 1 s before the last event, so both need a pass over the day.
struct DayScan {
    std::uint64_t n_events = 0;
    Ts first_ts = 0, last_ts = 0;  // local time
    std::vector<GapRange> gaps;
};

// Builds a DayScan from consecutive chunks. The first snapshot block of the day (before any
// non-snapshot book row) is the initial book, not a gap.
class DayScanner {
public:
    void add(std::span<const Event> ev);
    [[nodiscard]] DayScan finish();  // call once, after the last chunk

private:
    DayScan d_;
    bool seen_book_ = false, in_snap_ = false, mid_day_ = false;
    Ts last_book_ts_ = 0, last_snap_ts_ = 0, begin_ = 0;
};
// The gaps of a day held in memory.
void find_reconnect_gaps(std::span<const Event> ev, std::vector<GapRange>& out);

struct NoLookAhead {
    constexpr void operator()(std::span<const Event>) const noexcept {}
};

// Calls fn(e) for every event, but within each run of equal local_ts the trade rows
// first (in file order), then the other rows (in file order) (SPEC §5 A1-B2). A run cut
// by the end of the span is treated as complete: feed whole groups. Before event k is
// handled, ahead(ev[k..]) may prefetch for the events that follow; it must not change state.
template <class Fn, class Ahead = NoLookAhead>
void for_each_trades_first(std::span<const Event> ev, Fn&& fn, Ahead&& ahead = Ahead{}) {
    std::size_t i = 0;
    const std::size_t n = ev.size();
    while (i < n) {
        std::size_t j = i + 1;
        bool has_trade = ev[i].is_trade();
        while (j < n && ev[j].local_ts_us == ev[i].local_ts_us) has_trade |= ev[j++].is_trade();
        bool sorted = true;  // already trades-first?
        if (has_trade)
            for (std::size_t k = i + 1; k < j && sorted; ++k) sorted = !(ev[k].is_trade() && !ev[k - 1].is_trade());
        if (sorted) {
            for (std::size_t k = i; k < j; ++k) {
                ahead(ev.subspan(k));
                fn(ev[k]);
            }
        } else {
            for (std::size_t k = i; k < j; ++k) {
                ahead(ev.subspan(k));
                if (ev[k].is_trade()) fn(ev[k]);
            }
            for (std::size_t k = i; k < j; ++k)
                if (!ev[k].is_trade()) fn(ev[k]);
        }
        i = j;
    }
}

// The same order over a source, whatever its chunk size: the last group of a chunk may go on
// in the next one, so it is held back in `carry` until its end is seen. The buffer keeps its
// capacity; the longest groups are snapshot blocks (about 2,000 rows).
template <class Fn, class Ahead = NoLookAhead>
void for_each_trades_first(EventSource& src, std::vector<Event>& carry, Fn&& fn, Ahead&& ahead = Ahead{}) {
    carry.clear();
    for (auto ch = src.next_chunk(); !ch.empty(); ch = src.next_chunk()) {
        std::size_t a = 0;
        if (!carry.empty()) {
            while (a < ch.size() && ch[a].local_ts_us == carry.front().local_ts_us) ++a;
            carry.insert(carry.end(), ch.begin(), ch.begin() + static_cast<std::ptrdiff_t>(a));
            if (a == ch.size()) continue;
            for_each_trades_first(std::span<const Event>(carry), fn, ahead);
            carry.clear();
        }
        std::size_t b = ch.size() - 1;
        while (b > a && ch[b - 1].local_ts_us == ch.back().local_ts_us) --b;
        for_each_trades_first(ch.subspan(a, b - a), fn, ahead);
        carry.assign(ch.begin() + static_cast<std::ptrdiff_t>(b), ch.end());
    }
    for_each_trades_first(std::span<const Event>(carry), fn, ahead);
    carry.clear();
}

}  // namespace mmsim
