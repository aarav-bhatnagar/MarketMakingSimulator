#pragma once
// Fixed-capacity node pool with an index-based intrusive free list (SPEC §4, order_pool).
//
// Nodes are addressed by 32-bit indices (half the size of a pointer, stable across
// moves of the owning engine). Free nodes are chained through the node's own `next`
// field, so the pool needs no side storage. All memory is allocated once in the
// constructor; alloc()/release() are O(1), branch-light and never allocate.
// Initially the free list is 0, 1, 2, ... so fresh allocations are sequential in memory.

#include <cstddef>
#include <cstdint>
#include <vector>

namespace mmsim {

inline constexpr std::uint32_t kNil = 0xFFFFFFFFu;  // null node index

// T must have a `std::uint32_t next` member.
template <class T>
class OrderPool {
public:
    explicit OrderPool(std::size_t capacity) : nodes_(capacity == 0 ? 1 : capacity) { reset(); }

    // Index of a free node, or kNil when the pool is exhausted. Contents are unspecified.
    [[nodiscard]] std::uint32_t alloc() noexcept {
        const std::uint32_t i = free_;
        if (i != kNil) {
            free_ = nodes_[i].next;
            ++live_;
        }
        return i;
    }
    void release(std::uint32_t i) noexcept {
        nodes_[i].next = free_;
        free_ = i;
        --live_;
    }
    // Returns every node to the free list (O(capacity)).
    void reset() noexcept {
        const std::size_t n = nodes_.size();
        for (std::size_t i = 0; i < n; ++i) nodes_[i].next = static_cast<std::uint32_t>(i + 1 < n ? i + 1 : kNil);
        free_ = 0;
        live_ = 0;
    }

    [[nodiscard]] T& operator[](std::uint32_t i) noexcept { return nodes_[i]; }
    [[nodiscard]] const T& operator[](std::uint32_t i) const noexcept { return nodes_[i]; }
    [[nodiscard]] T* data() noexcept { return nodes_.data(); }
    [[nodiscard]] const T* data() const noexcept { return nodes_.data(); }
    [[nodiscard]] std::size_t capacity() const noexcept { return nodes_.size(); }
    [[nodiscard]] std::size_t live() const noexcept { return live_; }
    [[nodiscard]] bool full() const noexcept { return free_ == kNil; }

private:
    std::vector<T> nodes_;
    std::uint32_t free_ = kNil;
    std::size_t live_ = 0;
};

}  // namespace mmsim
