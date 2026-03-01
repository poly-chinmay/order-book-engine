#pragma once

// ── Property-Based Fuzz Testing & Invariant Stress Harness ─
//
// - Generates randomized but valid event streams
// - Asserts 7 structural invariants after every event
// - Runs deterministic replay at the end to verify stability
// - Reports first violation with exact context
//
// Updated for pool-backed order book: traverses PoolLevel
// via intrusive linked list indices instead of std::list iterators.

#include "order_book.hpp"
#include "replay.hpp"
#include <vector>
#include <string>
#include <sstream>
#include <random>
#include <set>
#include <unordered_set>
#include <iostream>
#include <functional>

namespace ob {

// ── Invariant violation report ─────────────────────
struct InvariantViolation {
    size_t      event_index;
    std::string invariant_name;
    std::string detail;
    std::string last_snapshot;
};

// ── Helper: iterate orders in a pool level ─────────
template<typename Func>
inline void forEachInLevel(const OrderPool& pool, const PoolLevel& level, Func&& fn) {
    uint32_t idx = level.head;
    while (idx != POOL_INVALID) {
        fn(pool[idx].order, idx);
        idx = pool[idx].next;
    }
}

// ── Invariant Checker ──────────────────────────────
inline std::string checkInvariants(const OrderBook& book) {
    const auto& pool = book.pool();

    // 1. No empty price levels
    for (const auto& [price, level] : book.asks()) {
        if (level.empty()) {
            return "INV1: Empty ask level at price " + std::to_string(price);
        }
    }
    for (const auto& [price, level] : book.bids()) {
        if (level.empty()) {
            return "INV1: Empty bid level at price " + std::to_string(price);
        }
    }

    // 2. Order index count matches actual orders
    size_t actual_count = 0;
    for (const auto& [_, level] : book.asks()) {
        actual_count += level.size();
    }
    for (const auto& [_, level] : book.bids()) {
        actual_count += level.size();
    }
    if (actual_count != book.orderIndex().size()) {
        return "INV2: Index count (" + std::to_string(book.orderIndex().size()) +
               ") != actual count (" + std::to_string(actual_count) + ")";
    }

    // 3. Aggregate quantity > 0 per level
    for (const auto& [price, level] : book.asks()) {
        Quantity sum = 0;
        forEachInLevel(pool, level, [&](const Order& o, uint32_t) { sum += o.quantity; });
        if (sum == 0) {
            return "INV3: Ask level " + std::to_string(price) + " has zero aggregate qty";
        }
    }
    for (const auto& [price, level] : book.bids()) {
        Quantity sum = 0;
        forEachInLevel(pool, level, [&](const Order& o, uint32_t) { sum += o.quantity; });
        if (sum == 0) {
            return "INV3: Bid level " + std::to_string(price) + " has zero aggregate qty";
        }
    }

    // 4. FIFO: sequence strictly increasing within each level
    for (const auto& [price, level] : book.asks()) {
        Sequence prev = 0;
        bool first = true;
        forEachInLevel(pool, level, [&](const Order& o, uint32_t) {
            if (!first && o.sequence <= prev) {
                // Can't return from lambda, but we'll check after
            }
            prev = o.sequence;
            first = false;
        });
        // Re-check with explicit loop for proper error reporting
        uint32_t idx = level.head;
        Sequence ps = 0;
        while (idx != POOL_INVALID) {
            Sequence s = pool[idx].order.sequence;
            if (s <= ps && ps != 0) {
                return "INV4: FIFO violation at ask " + std::to_string(price) +
                       " seq " + std::to_string(s) + " <= " + std::to_string(ps);
            }
            ps = s;
            idx = pool[idx].next;
        }
    }
    for (const auto& [price, level] : book.bids()) {
        uint32_t idx = level.head;
        Sequence ps = 0;
        while (idx != POOL_INVALID) {
            Sequence s = pool[idx].order.sequence;
            if (s <= ps && ps != 0) {
                return "INV4: FIFO violation at bid " + std::to_string(price) +
                       " seq " + std::to_string(s) + " <= " + std::to_string(ps);
            }
            ps = s;
            idx = pool[idx].next;
        }
    }

    // 5. No crossed book: best_bid < best_ask
    auto best_bid = book.getBestBid();
    auto best_ask = book.getBestAsk();
    if (best_bid.has_value() && best_ask.has_value()) {
        if (best_bid.value() >= best_ask.value()) {
            return "INV5: Crossed book: bid " + std::to_string(best_bid.value()) +
                   " >= ask " + std::to_string(best_ask.value());
        }
    }

    // 6. Every indexed order matches its actual location
    for (const auto& [id, loc] : book.orderIndex()) {
        const auto& order = pool[loc.pool_idx].order;
        if (order.id != id) {
            return "INV6: Index id " + std::to_string(id) +
                   " points to order with id " + std::to_string(order.id);
        }
        if (order.price != loc.price) {
            return "INV6: Index price " + std::to_string(loc.price) +
                   " != order price " + std::to_string(order.price);
        }
        if (!pool[loc.pool_idx].active) {
            return "INV6: Index points to inactive pool slot " + std::to_string(loc.pool_idx);
        }
    }

    // 7. No duplicate order IDs across all levels
    std::unordered_set<OrderId> seen_ids;
    for (const auto& [_, level] : book.asks()) {
        forEachInLevel(pool, level, [&](const Order& o, uint32_t) {
            seen_ids.insert(o.id);
        });
    }
    for (const auto& [_, level] : book.bids()) {
        forEachInLevel(pool, level, [&](const Order& o, uint32_t) {
            seen_ids.insert(o.id);
        });
    }
    if (seen_ids.size() != book.orderIndex().size()) {
        return "INV7: Duplicate order IDs detected (" +
               std::to_string(seen_ids.size()) + " unique vs " +
               std::to_string(book.orderIndex().size()) + " indexed)";
    }

    return "";  // all good
}

// ── Event Generator Configuration ──────────────────
struct FuzzConfig {
    size_t   num_events    = 10000;
    double   cancel_prob   = 0.30;
    Price    price_min     = 98;
    Price    price_max     = 102;
    Quantity qty_min       = 1;
    Quantity qty_max       = 50;
    uint64_t seed          = 42;
};

// ── Generate a deterministic fuzzed event stream ───
inline std::vector<OrderEvent> generateFuzzStream(const FuzzConfig& cfg) {
    std::mt19937_64 rng(cfg.seed);
    std::uniform_real_distribution<double> prob(0.0, 1.0);
    std::uniform_int_distribution<Price> price_dist(cfg.price_min, cfg.price_max);
    std::uniform_int_distribution<Quantity> qty_dist(cfg.qty_min, cfg.qty_max);
    std::uniform_int_distribution<int> side_dist(0, 1);

    std::vector<OrderEvent> events;
    std::vector<OrderId> live_ids;
    OrderId next_id = 1;

    for (size_t i = 0; i < cfg.num_events; ++i) {
        if (!live_ids.empty() && prob(rng) < cfg.cancel_prob) {
            std::uniform_int_distribution<size_t> idx_dist(0, live_ids.size() - 1);
            size_t idx = idx_dist(rng);
            OrderId cancel_id = live_ids[idx];
            live_ids[idx] = live_ids.back();
            live_ids.pop_back();
            events.push_back(OrderEvent::cancel(cancel_id));
        } else {
            Side side = side_dist(rng) == 0 ? Side::Buy : Side::Sell;
            Price price = price_dist(rng);
            Quantity qty = qty_dist(rng);
            OrderId id = next_id++;

            events.push_back(OrderEvent::add(
                Order{ id, side, OrderType::Limit, price, qty }
            ));
            live_ids.push_back(id);
        }
    }

    return events;
}

// ── Run Fuzz with Invariant Checking ───────────────
inline std::optional<InvariantViolation> runFuzz(
    const std::vector<OrderEvent>& events,
    std::ostream& log)
{
    OrderBook book;

    for (size_t i = 0; i < events.size(); ++i) {
        book.processEvent(events[i]);

        std::string violation = checkInvariants(book);
        if (!violation.empty()) {
            return InvariantViolation{
                i,
                violation,
                "Event: " + std::string(to_string(events[i].action)) +
                    " id=" + std::to_string(events[i].order.id),
                book.snapshot()
            };
        }
    }

    std::ostringstream replay_report;
    bool replay_ok = verifyDeterminism(events, replay_report);
    if (!replay_ok) {
        return InvariantViolation{
            events.size(),
            "REPLAY_DRIFT",
            replay_report.str(),
            book.snapshot()
        };
    }

    log << "FUZZ OK: " << events.size() << " events, "
        << book.totalOrderCount() << " final orders, "
        << "replay verified.\n";

    return std::nullopt;
}

} // namespace ob
