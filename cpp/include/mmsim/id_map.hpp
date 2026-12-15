#pragma once
// Open-addressing flat hash map: 64-bit key -> 32-bit value (SPEC §4, id_map).
//
// * Linear probing over a power-of-two slot array. Home slot = a cheap xor-shift fold
//   of the key masked to the table size: sequential IDs (the common case: exchange and
//   phantom IDs are counters) occupy consecutive slots, which keeps lookups cache-hot.
//   (v1 used Fibonacci hashing; build with /DMMSIM_IDMAP_FIBONACCI=1 to compare.)
// * Deletion by backward shift (no tombstones), so probe lengths never degrade
//   under insert/erase churn and the table never needs a cleanup rehash.
// * Pre-sized: capacity = bit_ceil(2 * max_entries), so the load factor stays
//   <= 0.5 while size <= max_entries. insert() refuses (Full) beyond max_entries
//   instead of allocating; grow() is available for owners that want growth
//   (l3_synth diagnostics), the matching engine never calls it.
// * Every key value is valid (emptiness is encoded in the value: kEmpty).
// No allocation after construction (except grow()), no exceptions.

#include <bit>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace mmsim {

class IdMap {
public:
    static constexpr std::uint32_t kEmpty = 0xFFFFFFFFu;  // "not found" and empty-slot marker
    enum class Insert : std::uint8_t { Inserted, Exists, Full };

    explicit IdMap(std::size_t max_entries = 1024) { init(max_entries); }

    [[nodiscard]] std::size_t size() const noexcept { return size_; }
    [[nodiscard]] std::size_t capacity() const noexcept { return slots_.size(); }
    [[nodiscard]] std::size_t max_entries() const noexcept { return max_; }

    // Value for key, or kEmpty.
    [[nodiscard]] std::uint32_t find(std::uint64_t key) const noexcept {
        std::size_t i = home(key);
        for (;;) {
            const Slot& s = slots_[i];
            if (s.val == kEmpty) return kEmpty;
            if (s.key == key) return s.val;
            i = (i + 1) & mask_;
        }
    }

    // val must not be kEmpty.
    Insert insert(std::uint64_t key, std::uint32_t val) noexcept {
        std::size_t i = home(key);
        for (;;) {
            Slot& s = slots_[i];
            if (s.val == kEmpty) break;
            if (s.key == key) return Insert::Exists;
            i = (i + 1) & mask_;
        }
        if (size_ >= max_) return Insert::Full;
        slots_[i].key = key;
        slots_[i].val = val;
        ++size_;
        return Insert::Inserted;
    }

    // Overwrites the value of an existing key; returns false if absent.
    bool assign(std::uint64_t key, std::uint32_t val) noexcept {
        std::size_t i = home(key);
        for (;;) {
            Slot& s = slots_[i];
            if (s.val == kEmpty) return false;
            if (s.key == key) {
                s.val = val;
                return true;
            }
            i = (i + 1) & mask_;
        }
    }

    // Removes key (backward-shift deletion). Returns false if absent.
    bool erase(std::uint64_t key) noexcept {
        std::size_t i = home(key);
        for (;;) {
            const Slot& s = slots_[i];
            if (s.val == kEmpty) return false;
            if (s.key == key) break;
            i = (i + 1) & mask_;
        }
        // Shift later members of the probe run back into the hole when their home
        // position is not inside the cyclic interval (hole, j].
        std::size_t j = i;
        for (;;) {
            j = (j + 1) & mask_;
            Slot& sj = slots_[j];
            if (sj.val == kEmpty) break;
            const std::size_t h = home(sj.key);
            if (((j - h) & mask_) >= ((j - i) & mask_)) {
                slots_[i] = sj;
                i = j;
            }
        }
        slots_[i].val = kEmpty;
        --size_;
        return true;
    }

    void clear() noexcept {
        for (Slot& s : slots_) s.val = kEmpty;
        size_ = 0;
    }

    // Doubles max_entries and rehashes (allocates). Not used on hot paths.
    void grow() {
        std::vector<Slot> old;
        old.swap(slots_);
        init(max_ * 2);
        for (const Slot& s : old)
            if (s.val != kEmpty) insert(s.key, s.val);
    }

    // Longest probe distance currently in the table (diagnostics / tests).
    [[nodiscard]] std::size_t max_probe() const noexcept {
        std::size_t m = 0;
        for (std::size_t j = 0; j < slots_.size(); ++j)
            if (slots_[j].val != kEmpty) {
                const std::size_t d = (j - home(slots_[j].key)) & mask_;
                if (d > m) m = d;
            }
        return m;
    }

private:
    struct Slot {
        std::uint64_t key;
        std::uint32_t val;
        std::uint32_t pad;
    };
    static_assert(sizeof(Slot) == 16);

    void init(std::size_t max_entries) {
        if (max_entries < 8) max_entries = 8;
        max_ = max_entries;
        const std::size_t cap = std::bit_ceil(max_entries * 2);
        slots_.assign(cap, Slot{0, kEmpty, 0});
        mask_ = cap - 1;
        shift_ = 64 - std::countr_zero(cap);
        size_ = 0;
    }
    [[nodiscard]] std::size_t home(std::uint64_t key) const noexcept {
#if MMSIM_IDMAP_FIBONACCI
        return static_cast<std::size_t>((key * 0x9E3779B97F4A7C15ull) >> shift_);
#else
        // Locality-preserving fold (M3 optimisation 1): consecutive IDs land in
        // consecutive slots, so the live working set of a sequential-ID stream stays in
        // a few cache lines instead of one random DRAM line per lookup. High bits are
        // folded in so keys differing only above bit 32 (k << 32) do not collide.
        std::uint64_t h = key ^ (key >> 32);
        h ^= h >> 20;
        return static_cast<std::size_t>(h) & mask_;
#endif
    }

    std::vector<Slot> slots_;
    std::size_t mask_ = 0;
    int shift_ = 64;
    std::size_t size_ = 0;
    std::size_t max_ = 0;
};

}  // namespace mmsim
