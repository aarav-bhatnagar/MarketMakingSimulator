#pragma once
// (side, price) -> 32-bit value, for every valid price. Two array reads and no probing:
// prices are split into pages of 4096 ticks, a directory maps a price page to its slots,
// and pages are allocated when a price in them is first inserted. Neighbouring prices share
// cache lines. Unused price pages point at page 0, which is always empty, so find() has no
// branch on the page.
//
// It replaces IdMap as the level index of l3_synth (M9): over a full day the tracked levels
// spread across more ticks than the hash table had slots, and its probe runs kept growing.
#include <cstddef>
#include <cstdint>
#include <vector>

#include "mmsim/prefetch.hpp"
#include "mmsim/types.hpp"

namespace mmsim {

class LevelIndex {
public:
    static constexpr std::uint32_t kEmpty = 0xFFFFFFFFu;

    LevelIndex() : dir_(kDirSize, 0), slots_(kPageSlots, kEmpty) {}

    // Value at (s, px), or kEmpty.
    [[nodiscard]] std::uint32_t find(Side s, Px px) const noexcept { return px < 0 ? kEmpty : slots_[slot(s, px)]; }
    void prefetch_slot(Side s, Px px) const noexcept {
        if (px >= 0) prefetch(&slots_[slot(s, px)]);
    }
    // Inserts or overwrites; px >= 0. Allocates when px is the first price of its page.
    void set(Side s, Px px, std::uint32_t v) {
        std::uint32_t& page = dir_[static_cast<std::size_t>(px >> kPageBits)];
        if (page == 0) {
            page = static_cast<std::uint32_t>(slots_.size() / kPageSlots);
            slots_.resize(slots_.size() + kPageSlots, kEmpty);
        }
        slots_[slot(s, px)] = v;
    }
    void clear() noexcept {
        dir_.assign(kDirSize, 0);
        slots_.resize(kPageSlots);
    }

private:
    static constexpr int kPageBits = 12;
    static constexpr std::size_t kPageSlots = std::size_t{2} << kPageBits;
    static constexpr std::size_t kDirSize = std::size_t{1} << (31 - kPageBits);

    [[nodiscard]] std::size_t slot(Side s, Px px) const noexcept {
        const auto p = static_cast<std::size_t>(px);
        return dir_[p >> kPageBits] * kPageSlots + ((p & ((std::size_t{1} << kPageBits) - 1)) << 1) +
               static_cast<std::size_t>(s);
    }

    std::vector<std::uint32_t> dir_;    // price page -> slot page
    std::vector<std::uint32_t> slots_;  // page 0 stays empty
};

}  // namespace mmsim
