#pragma once

// ── Bounded Lock-Free MPSC Sequenced Ring Buffer ───
//
// A multi-producer, single-consumer queue with strict
// sequence-ordered dequeue semantics.
//
// DESIGN:
//   - Fixed capacity (power-of-two, enforced at compile time)
//   - Per-slot atomic sequence tag for lap detection
//   - Cache-line-aligned slots to prevent false sharing
//   - Zero allocation on hot path
//   - Strict dequeue ordering: consumer always gets events
//     in the order determined by atomic fetch_add
//
// MEMORY ORDERING:
//   - write_cursor.fetch_add: relaxed (ticket dispenser only)
//   - Producer spin-load on slot.seq: acquire (wait for consumer to free slot)
//   - Producer commit store: release (publishes data to consumer)
//   - Consumer load on slot.seq: acquire (synchronizes with producer commit)
//   - Consumer reset store: release (publishes slot availability to producers)
//
// CORRECTNESS GUARANTEES:
//   1. No producer can overwrite unconsumed slot (spin until freed)
//   2. No consumer can read partially written data (acquire/release pair)
//   3. No lost events (every fetch_add slot is eventually consumed)
//   4. No duplicated events (each slot consumed exactly once)
//   5. No ABA (monotonic sequence tags can never repeat during lifetime)
//   6. Consumer always processes in strict sequence order
//
// SLOT INITIALIZATION:
//   slot[i].sequence = i
//
//   Why: A producer assigned seq=S targets slot[S & mask].
//   It spins until slot.sequence == S, meaning the slot has been
//   released by the consumer (who stores S after consuming S - capacity).
//   Initial slot[i].sequence = i means slot i is "free for sequence i"
//   on the very first lap — no prior consumer release needed.

#include <atomic>
#include <cstdint>
#include <cstddef>
#include <new>
#include <type_traits>
#include <thread>

#ifdef _MSC_VER
#include <intrin.h>
#define MPSC_PAUSE() _mm_pause()
#elif defined(__x86_64__) || defined(__i386__)
#define MPSC_PAUSE() __builtin_ia32_pause()
#elif defined(__aarch64__)
#define MPSC_PAUSE() asm volatile("yield" ::: "memory")
#else
#define MPSC_PAUSE() ((void)0)
#endif

namespace mpsc {

// ── Cache line size ────────────────────────────────
// 64 bytes on x86, most ARM. Conservative default.
static constexpr size_t CACHE_LINE_SIZE = 64;

// ── Slot: data + atomic sequence tag ───────────────
// Cache-line-aligned to prevent false sharing between
// adjacent slots. sequence is the commit/release flag.
template <typename T>
struct alignas(CACHE_LINE_SIZE) Slot {
    std::atomic<uint64_t> sequence;
    T data;

    // Padding to ensure each slot occupies full cache line(s)
    // This prevents a producer writing slot[i+1] from
    // invalidating the cache line containing slot[i].
    static constexpr size_t used = sizeof(std::atomic<uint64_t>) + sizeof(T);
    static constexpr size_t pad_size =
        (CACHE_LINE_SIZE - (used % CACHE_LINE_SIZE)) % CACHE_LINE_SIZE;
    char padding[pad_size > 0 ? pad_size : 1];
};

// ── MPSC Queue ─────────────────────────────────────
template <typename T, size_t Capacity>
class Queue {
    static_assert(Capacity > 0, "Capacity must be > 0");
    static_assert((Capacity & (Capacity - 1)) == 0,
                  "Capacity must be a power of two");

public:
    Queue() {
        // Initialize each slot's sequence to its index.
        // This means: slot[i] is "free for sequence i" initially.
        for (size_t i = 0; i < Capacity; ++i) {
            slots_[i].sequence.store(i, std::memory_order_relaxed);
        }
        write_cursor_.store(0, std::memory_order_relaxed);
        read_cursor_ = 0;
    }

    // Non-copyable, non-movable (contains atomics)
    Queue(const Queue&) = delete;
    Queue& operator=(const Queue&) = delete;

    // ── Producer: enqueue (blocking spin) ──────────
    //
    // 1. fetch_add(1, relaxed) → get unique sequence S
    // 2. Target slot = buffer[S & mask]
    // 3. Spin until slot.sequence == S (slot is free for this sequence)
    // 4. Write data
    // 5. Store S+1 to slot.sequence with release (commit)
    //
    // Returns the assigned sequence number.
    //
    // WHY step 3 prevents overwriting unconsumed slots:
    //   If the consumer hasn't freed slot[S & mask] yet, its sequence
    //   tag still holds a value < S (from a previous lap). The producer
    //   spins until the consumer resets it to S. No overwrite possible.
    //
    // WHY S+1 is stored (not S):
    //   The consumer checks for slot.sequence == read_cursor + 1.
    //   Storing S+1 signals "data for sequence S is committed and ready."
    //   This distinguishes "free for writing" (seq == S) from
    //   "committed and readable" (seq == S+1).
    //
    uint64_t enqueue(const T& item) {
        uint64_t seq = write_cursor_.fetch_add(1, std::memory_order_relaxed);
        Slot<T>& slot = slots_[seq & mask_];

        // Spin until this slot is free for our sequence.
        // acquire: synchronizes with consumer's release store that freed this slot.
        uint64_t spin_count = 0;
        while (slot.sequence.load(std::memory_order_acquire) != seq) {
            if (++spin_count % 1024 == 0) {
                // Progressive backoff: yield after sustained spinning.
                // Prevents burning 100% CPU when queue is full.
                std::this_thread::yield();
            } else {
                MPSC_PAUSE();
            }
        }

        // Write data. Non-atomic. Safe because:
        //   - No other producer targets this slot (unique seq via fetch_add)
        //   - Consumer won't read until we commit (seq+1 not stored yet)
        slot.data = item;

        // Commit: publish data to consumer.
        // release: all prior writes (slot.data) are visible to
        // any thread that does an acquire load on this atomic.
        slot.sequence.store(seq + 1, std::memory_order_release);

        return seq;
    }

    // ── Producer: try_enqueue (non-blocking) ───────
    // Returns true if enqueued, false if slot not available.
    // Does NOT spin. Useful for backpressure detection.
    bool try_enqueue(const T& item, uint64_t& out_seq) {
        uint64_t seq = write_cursor_.load(std::memory_order_relaxed);

        for (;;) {
            Slot<T>& slot = slots_[seq & mask_];
            uint64_t slot_seq = slot.sequence.load(std::memory_order_acquire);

            if (slot_seq == seq) {
                // Slot is free. Try to claim it.
                if (write_cursor_.compare_exchange_weak(
                        seq, seq + 1, std::memory_order_relaxed)) {
                    slot.data = item;
                    slot.sequence.store(seq + 1, std::memory_order_release);
                    out_seq = seq;
                    return true;
                }
                // CAS failed — another producer claimed it. Retry with updated seq.
            } else if (slot_seq < seq) {
                // Slot not yet freed by consumer. Queue is full.
                return false;
            } else {
                // slot_seq > seq: another producer already committed here.
                // Re-read write_cursor and try next slot.
                seq = write_cursor_.load(std::memory_order_relaxed);
            }
        }
    }

    // ── Consumer: dequeue (non-blocking) ───────────
    //
    // 1. Target slot = buffer[read_cursor & mask]
    // 2. Expected sequence = read_cursor + 1 (committed marker)
    // 3. If slot.sequence == expected:
    //      - Read data
    //      - Store read_cursor + Capacity to free slot for next lap
    //      - Advance read_cursor
    //      - Return true
    // 4. Else: queue empty, return false
    //
    // WHY capacity offset is used in reset:
    //   After consuming slot at index i for sequence S,
    //   the next producer to use this slot will have sequence S + Capacity.
    //   Storing (S + Capacity) == (read_cursor + Capacity) marks the slot
    //   as "free for sequence S + Capacity" — the correct next lap value.
    //
    // WHY no ABA:
    //   Sequence tags are monotonically increasing. Slot i transitions:
    //   i → i+1 → i+Cap → i+Cap+1 → i+2*Cap → ...
    //   No value ever repeats. A producer spinning for seq=S can never
    //   confuse it with seq=S+Capacity because they are different integers.
    //
    // WHY read_cursor is not atomic:
    //   Only the consumer reads and writes read_cursor. No other thread
    //   accesses it. No synchronization needed.
    //
    bool dequeue(T& item) {
        Slot<T>& slot = slots_[read_cursor_ & mask_];
        uint64_t expected = read_cursor_ + 1;

        // acquire: synchronizes with producer's release store (commit).
        // After this succeeds, we are guaranteed to see the data
        // written by the producer before its release store.
        if (slot.sequence.load(std::memory_order_acquire) != expected) {
            return false;  // Not committed yet — queue empty or producer in progress
        }

        // Read data. Safe: producer has committed (release), we acquired.
        item = slot.data;

        // Free slot for next lap.
        // release: ensures our read of slot.data is complete before
        // a producer on the next lap sees the slot as free and overwrites.
        slot.sequence.store(read_cursor_ + Capacity, std::memory_order_release);

        read_cursor_++;
        return true;
    }

    // ── Consumer: blocking dequeue with spin ───────
    T dequeue_blocking() {
        T item;
        uint64_t spin_count = 0;
        while (!dequeue(item)) {
            if (++spin_count % 1024 == 0) {
                std::this_thread::yield();
            } else {
                MPSC_PAUSE();
            }
        }
        return item;
    }

    // ── Accessors (for testing/diagnostics) ────────
    uint64_t write_pos() const { return write_cursor_.load(std::memory_order_relaxed); }
    uint64_t read_pos()  const { return read_cursor_; }
    size_t   capacity()  const { return Capacity; }

private:
    static constexpr uint64_t mask_ = Capacity - 1;

    // ── Layout: separate cache lines for cursors ───
    // write_cursor_ is hammered by all producers.
    // read_cursor_ is accessed only by consumer.
    // They MUST NOT share a cache line.
    alignas(CACHE_LINE_SIZE) std::atomic<uint64_t> write_cursor_;
    char pad1_[CACHE_LINE_SIZE - sizeof(std::atomic<uint64_t>)];

    alignas(CACHE_LINE_SIZE) uint64_t read_cursor_;
    char pad2_[CACHE_LINE_SIZE - sizeof(uint64_t)];

    // ── Slot array ─────────────────────────────────
    // Each slot is cache-line-aligned individually.
    alignas(CACHE_LINE_SIZE) Slot<T> slots_[Capacity];
};

} // namespace mpsc
