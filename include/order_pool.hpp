#pragma once

// ── Contiguous Order Pool ──────────────────────────
//
// A pre-allocated, cache-friendly backing store for all orders.
//
// Orders are stored in a contiguous std::vector<PoolSlot>.
// Each slot contains the Order data + intrusive doubly-linked
// list indices for FIFO traversal within a price level.
//
// Free slots are managed via a singly-linked free list
// (reusing the 'next' field), ensuring zero heap allocation
// in steady state.
//
// Determinism guarantee:
//   - Pool growth is deterministic (vector doubles)
//   - Free-list is LIFO stack (push_front/pop_front)
//   - Slot assignment is deterministic for identical event streams

#include "order.hpp"
#include <vector>
#include <cstdint>

namespace ob {

static constexpr uint32_t POOL_INVALID = UINT32_MAX;

// ── Pool Slot: Order + intrusive linked list ───────
struct PoolSlot {
    Order    order;
    uint32_t next   = POOL_INVALID;  // next in price level (or free list)
    uint32_t prev   = POOL_INVALID;  // prev in price level
    bool     active = false;         // in-use flag
};

// ── Pool Level: head/tail of a FIFO queue ──────────
// Replaces std::list<Order> as the value type in the
// price-level map.
struct PoolLevel {
    uint32_t head  = POOL_INVALID;
    uint32_t tail  = POOL_INVALID;
    uint32_t count = 0;

    bool   empty() const { return count == 0; }
    size_t size()  const { return count; }
};

// ── Order Pool: contiguous backing store ───────────
class OrderPool {
public:
    OrderPool() = default;

    // Reserve initial capacity (optional, reduces early reallocs)
    explicit OrderPool(size_t initial_capacity) {
        slots_.reserve(initial_capacity);
    }

    // ── Allocate a slot, return its index ──────────
    // Reuses free-list slots first, then grows the vector.
    uint32_t allocate(Order order) {
        uint32_t idx;

        if (free_head_ != POOL_INVALID) {
            // Reuse from free list
            idx = free_head_;
            free_head_ = slots_[idx].next;
        } else {
            // Grow the vector
            idx = static_cast<uint32_t>(slots_.size());
            slots_.emplace_back();
        }

        auto& slot = slots_[idx];
        slot.order  = std::move(order);
        slot.next   = POOL_INVALID;
        slot.prev   = POOL_INVALID;
        slot.active = true;

        return idx;
    }

    // ── Deallocate a slot back to the free list ────
    void deallocate(uint32_t idx) {
        auto& slot = slots_[idx];
        slot.active = false;
        slot.next   = free_head_;
        slot.prev   = POOL_INVALID;
        free_head_  = idx;
    }

    // ── Access ─────────────────────────────────────
    PoolSlot&       operator[](uint32_t idx)       { return slots_[idx]; }
    const PoolSlot& operator[](uint32_t idx) const { return slots_[idx]; }

    // ── Push to back of a level (FIFO insert) ──────
    void pushBack(PoolLevel& level, uint32_t idx) {
        if (level.tail == POOL_INVALID) {
            // Empty level
            level.head = idx;
            level.tail = idx;
        } else {
            // Link at tail
            slots_[level.tail].next = idx;
            slots_[idx].prev = level.tail;
            level.tail = idx;
        }
        level.count++;
    }

    // ── Pop from front of a level (FIFO consume) ───
    uint32_t popFront(PoolLevel& level) {
        uint32_t idx = level.head;
        if (idx == POOL_INVALID) return POOL_INVALID;

        uint32_t next = slots_[idx].next;
        level.head = next;
        if (next != POOL_INVALID) {
            slots_[next].prev = POOL_INVALID;
        } else {
            level.tail = POOL_INVALID;
        }
        level.count--;

        // Clean up removed slot's links
        slots_[idx].next = POOL_INVALID;
        slots_[idx].prev = POOL_INVALID;

        return idx;
    }

    // ── Unlink an arbitrary slot from its level ────
    void unlink(PoolLevel& level, uint32_t idx) {
        auto& slot = slots_[idx];

        if (slot.prev != POOL_INVALID) {
            slots_[slot.prev].next = slot.next;
        } else {
            level.head = slot.next;  // was head
        }

        if (slot.next != POOL_INVALID) {
            slots_[slot.next].prev = slot.prev;
        } else {
            level.tail = slot.prev;  // was tail
        }

        slot.next = POOL_INVALID;
        slot.prev = POOL_INVALID;
        level.count--;
    }

    // ── Access front order (FIFO peek) ─────────────
    Order& front(const PoolLevel& level) {
        return slots_[level.head].order;
    }
    const Order& front(const PoolLevel& level) const {
        return slots_[level.head].order;
    }

    // ── Const slot access (for snapshot building) ───
    const PoolSlot& slot(uint32_t idx) const { return slots_[idx]; }

    size_t capacity() const { return slots_.size(); }

private:
    std::vector<PoolSlot> slots_;
    uint32_t free_head_ = POOL_INVALID;
};

} // namespace ob
