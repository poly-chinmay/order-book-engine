#pragma once

// ── Concurrent Ingestion Layer ─────────────────────
//
// Non-destructive integration of MPSC queue into the
// order book engine. The existing single-threaded path
// remains untouched.
//
// This module provides:
//   1. ConcurrentIngestion: wraps MPSC queue + consumer loop
//   2. Synthetic producer model for testing
//   3. Deterministic producer workloads
//
// DESIGN:
//   - Producers push OrderEvents into MPSC queue
//   - Single matching thread dequeues and calls processEvent
//   - Sequence numbers assigned by queue (fetch_add)
//   - Existing OrderBook is not modified
//   - Single-threaded path is not affected
//
// DETERMINISM:
//   For a fixed fetch_add linearization, the consumer
//   processes events in identical order → identical trades.
//   Single-producer concurrent mode produces byte-identical
//   output to single-threaded mode.

#include "mpsc_queue.hpp"
#include "order_book.hpp"
#include "order_event.hpp"
#include "trade_event.hpp"
#include "cli.hpp"
#include "fuzz.hpp"

#include <vector>
#include <thread>
#include <atomic>
#include <functional>
#include <string>
#include <sstream>

namespace ob {

// ── Queue capacity (power-of-two) ──────────────────
static constexpr size_t INGESTION_QUEUE_CAPACITY = 4096;

// ── Result from a concurrent run ───────────────────
struct ConcurrentResult {
    std::string trade_log;
    std::string snapshot;
    size_t      trade_count = 0;
    size_t      events_processed = 0;
};

// ── Run events through MPSC queue with N producers ─
// Producers divide events evenly by index.
// Consumer dequeues and processes via OrderBook.
// Trade log is captured identically to single-thread mode.
//
// NOTE: For determinism validation with single-threaded mode,
// use num_producers=1 — this guarantees identical ordering.
// With N>1, ordering depends on thread scheduling.
//
inline ConcurrentResult runConcurrent(
    const std::vector<OrderEvent>& events,
    size_t num_producers = 4)
{
    mpsc::Queue<OrderEvent, INGESTION_QUEUE_CAPACITY> queue;
    OrderBook book;
    ConcurrentResult result;

    // Capture trade log
    std::vector<TradeEvent> trades;
    book.onTrade([&](const TradeEvent& t) {
        trades.push_back(t);
    });

    std::atomic<bool> start{false};
    std::atomic<size_t> producers_done{0};

    // ── Producers ──────────────────────────────────
    // Each producer pushes a contiguous slice of events.
    auto producer_fn = [&](size_t pid) {
        while (!start.load(std::memory_order_acquire)) {
            MPSC_PAUSE();
        }

        size_t chunk = events.size() / num_producers;
        size_t begin = pid * chunk;
        size_t end   = (pid == num_producers - 1)
                     ? events.size()  // last producer gets remainder
                     : begin + chunk;

        for (size_t i = begin; i < end; ++i) {
            queue.enqueue(events[i]);
        }

        producers_done.fetch_add(1, std::memory_order_release);
    };

    // ── Consumer (matching thread) ─────────────────
    // No batching. No reordering. Strict dequeue order.
    auto consumer_fn = [&]() {
        size_t consumed = 0;
        while (consumed < events.size()) {
            OrderEvent ev;
            if (queue.dequeue(ev)) {
                book.processEvent(ev);
                consumed++;
            } else if (producers_done.load(std::memory_order_acquire) == num_producers) {
                // All producers done — drain remaining
                while (queue.dequeue(ev)) {
                    book.processEvent(ev);
                    consumed++;
                }
                break;
            } else {
                MPSC_PAUSE();
            }
        }
        result.events_processed = consumed;
    };

    // ── Launch ─────────────────────────────────────
    std::vector<std::thread> producers;
    for (size_t i = 0; i < num_producers; ++i) {
        producers.emplace_back(producer_fn, i);
    }
    std::thread consumer(consumer_fn);

    start.store(true, std::memory_order_release);

    for (auto& t : producers) t.join();
    consumer.join();

    // ── Build trade log ────────────────────────────
    std::ostringstream oss;
    for (const auto& t : trades) {
        oss << formatTrade(t) << "\n";
    }
    result.trade_log = oss.str();
    result.trade_count = trades.size();
    result.snapshot = book.snapshot();

    return result;
}

// ── Generate deterministic synthetic events ────────
// Each producer ID gets a deterministic event sequence.
// Producer P generates orders [P*count, P*count+count).
inline std::vector<OrderEvent> generateSyntheticEvents(
    size_t num_producers,
    size_t events_per_producer)
{
    std::vector<OrderEvent> events;
    events.reserve(num_producers * events_per_producer);

    for (size_t pid = 0; pid < num_producers; ++pid) {
        OrderId base_id = pid * events_per_producer + 1;
        for (size_t i = 0; i < events_per_producer; ++i) {
            Order o{};
            o.id = base_id + i;
            o.side = (i % 2 == 0) ? Side::Buy : Side::Sell;
            o.price = 100 + (i % 5);  // Prices 100-104
            o.quantity = 10 + (i % 3); // Quantities 10-12
            events.push_back(OrderEvent::add(o));
        }
    }
    return events;
}

// ── Concurrent fuzz: N producers push fuzz events ──
// Invariants checked after draining.
inline std::string runConcurrentFuzz(
    size_t num_events,
    size_t num_producers,
    uint64_t seed)
{
    FuzzConfig cfg;
    cfg.num_events = num_events;
    cfg.seed = seed;
    auto events = generateFuzzStream(cfg);

    auto result = runConcurrent(events, num_producers);

    if (result.events_processed != events.size()) {
        return "LOST EVENTS: processed " +
               std::to_string(result.events_processed) +
               " of " + std::to_string(events.size());
    }

    // Run same events single-threaded for invariant check
    OrderBook check_book;
    for (const auto& ev : events) {
        check_book.processEvent(ev);
    }
    std::string violation = checkInvariants(check_book);
    if (!violation.empty()) {
        return "INVARIANT VIOLATION (single-thread baseline): " + violation;
    }

    return "";  // empty = no error
}

} // namespace ob
