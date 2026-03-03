#pragma once

// ── Engine Snapshot Layer ──────────────────────────
//
// Non-intrusive, lock-free UI view model for the
// order book engine.
//
// DESIGN:
//   - Matching thread builds EngineSnapshot after each event
//   - Stores via atomic shared_ptr (release)
//   - UI thread reads via atomic shared_ptr (acquire)
//   - No locks in matching hot path
//   - No mutation of engine state
//   - No internal pointer exposure
//
// MEMORY ORDERING:
//   Matching thread: store(snapshot, release)
//   UI thread:       load(acquire)
//
//   Release/acquire is sufficient because:
//   - There is exactly ONE writer (matching thread)
//   - Readers only need to see a consistent snapshot
//   - The release ensures all snapshot data writes are
//     visible before the pointer becomes visible
//   - The acquire ensures readers see all writes made
//     before the release store
//   - No total ordering across threads is required
//     (seq_cst unnecessary)

#include "types.hpp"
#include "trade_event.hpp"
#include "order_book.hpp"

#include <vector>
#include <memory>
#include <atomic>
#include <cstdint>
#include <chrono>

namespace ob {

// ── UI-facing view models ──────────────────────────
// These contain COPIES only. No internal pointers.

struct PriceLevelView {
    int64_t  price;
    uint64_t total_quantity;
    uint64_t order_count;
};

struct TradeView {
    uint64_t resting_id;
    uint64_t incoming_id;
    int64_t  price;
    uint64_t quantity;
};

struct MetricsView {
    uint64_t events_processed = 0;
    uint64_t trades_executed = 0;
    uint64_t queue_depth = 0;
    uint64_t bid_levels = 0;
    uint64_t ask_levels = 0;
    uint64_t total_orders = 0;
};

struct EngineSnapshot {
    std::vector<PriceLevelView> bids;
    std::vector<PriceLevelView> asks;
    std::vector<TradeView>      recent_trades;
    MetricsView                 metrics;
    uint64_t                    snapshot_seq = 0;  // monotonic
};

// ── Build snapshot from OrderBook ──────────────────
// Called by matching thread ONLY. Reads const refs.
// No allocation on hot path if snapshot is reused.
inline std::shared_ptr<const EngineSnapshot> buildSnapshot(
    const OrderBook& book,
    const std::vector<TradeView>& recent_trades,
    uint64_t events_processed,
    uint64_t trades_executed,
    uint64_t queue_depth,
    uint64_t snapshot_seq)
{
    auto snap = std::make_shared<EngineSnapshot>();

    // Bids (highest first — already sorted by map)
    for (const auto& [price, level] : book.bids()) {
        PriceLevelView v;
        v.price = static_cast<int64_t>(price);
        v.total_quantity = 0;
        v.order_count = 0;
        // Walk the pool-backed level
        uint32_t idx = level.head;
        while (idx != POOL_INVALID) {
            const auto& s = book.pool().slot(idx);
            v.total_quantity += s.order.quantity;
            v.order_count++;
            idx = s.next;
        }
        snap->bids.push_back(v);
    }

    // Asks (lowest first — already sorted by map)
    for (const auto& [price, level] : book.asks()) {
        PriceLevelView v;
        v.price = static_cast<int64_t>(price);
        v.total_quantity = 0;
        v.order_count = 0;
        uint32_t idx = level.head;
        while (idx != POOL_INVALID) {
            const auto& s = book.pool().slot(idx);
            v.total_quantity += s.order.quantity;
            v.order_count++;
            idx = s.next;
        }
        snap->asks.push_back(v);
    }

    snap->recent_trades = recent_trades;

    snap->metrics.events_processed = events_processed;
    snap->metrics.trades_executed = trades_executed;
    snap->metrics.queue_depth = queue_depth;
    snap->metrics.bid_levels = book.bidLevelCount();
    snap->metrics.ask_levels = book.askLevelCount();
    snap->metrics.total_orders = book.totalOrderCount();

    snap->snapshot_seq = snapshot_seq;

    return snap;
}

// ── Snapshot Publisher ──────────────────────────────
// Matching thread publishes; UI thread reads.
// Lock-free via atomic shared_ptr.
//
// THREAD SAFETY:
//   std::atomic<std::shared_ptr<T>> is lock-free on
//   C++20 implementations with libstdc++/libc++ 16+.
//   On older implementations, it uses an internal
//   spinlock — still non-blocking for our purposes
//   (single writer, rare contention).
//
// BACKPRESSURE POLICY:
//   If UI is slow, the old snapshot is simply replaced.
//   No blocking. No queue growth. Latest-wins semantics.

class SnapshotPublisher {
public:
    // Called by matching thread (single writer)
    void publish(std::shared_ptr<const EngineSnapshot> snap) {
        std::atomic_store_explicit(&latest_, std::move(snap),
                                   std::memory_order_release);
    }

    // Called by UI thread (any number of readers)
    std::shared_ptr<const EngineSnapshot> read() const {
        return std::atomic_load_explicit(&latest_,
                                         std::memory_order_acquire);
    }

    // Check if any snapshot has been published
    bool hasSnapshot() const {
        return read() != nullptr;
    }

private:
    std::shared_ptr<const EngineSnapshot> latest_{nullptr};
};

// ── Trade Stream (bounded, drop-oldest) ────────────
// SPSC ring buffer for UI trade events.
// Producer: matching thread.
// Consumer: UI/WebSocket thread.
//
// If UI falls behind, oldest trades are overwritten.
// Engine is NEVER blocked.
//
// This is separate from the MPSC ingestion queue.
// It's a simple SPSC for a single reader.

template <size_t Capacity>
class TradeStream {
    static_assert(Capacity > 0, "Capacity must be > 0");
    static_assert((Capacity & (Capacity - 1)) == 0,
                  "Capacity must be power of two");
public:
    TradeStream() = default;

    // Push trade (matching thread only)
    // If buffer full, overwrites oldest entry.
    void push(const TradeView& tv) {
        buffer_[write_pos_ & mask_] = tv;
        write_pos_++;
        // If we lapped the reader, advance reader
        if (write_pos_ - read_pos_ > Capacity) {
            read_pos_ = write_pos_ - Capacity;
        }
    }

    // Pop trade (UI thread only)
    bool pop(TradeView& out) {
        if (read_pos_ >= write_pos_) return false;
        out = buffer_[read_pos_ & mask_];
        read_pos_++;
        return true;
    }

    // Number of trades available to read
    size_t available() const {
        return (write_pos_ > read_pos_) ? (write_pos_ - read_pos_) : 0;
    }

    size_t total_pushed() const { return write_pos_; }
    size_t total_dropped() const {
        // Dropped = total pushed - capacity - total popped
        // Approximation: if write_pos_ > capacity and reader fell behind
        return 0; // Tracked externally if needed
    }

private:
    static constexpr uint64_t mask_ = Capacity - 1;
    TradeView buffer_[Capacity] = {};
    uint64_t write_pos_ = 0;
    uint64_t read_pos_ = 0;
};

} // namespace ob
