#pragma once

// ── Deterministic Replay & Drift Detection Harness ─
//
// This harness is the primary correctness oracle.
//
// Design:
//   1. Accept a deterministic event stream (vector<OrderEvent>)
//   2. Run the stream through a fresh OrderBook
//   3. Capture trade log (serialized) + book snapshot
//   4. Run again through another fresh OrderBook
//   5. Compare exactly — no tolerance, no fuzzing
//
// Serialization format:
//   Trade:    "T|{resting_id}|{incoming_id}|{price}|{quantity}"
//   Ask:      "A|{price}|{order_id}|{quantity}|{sequence}"
//   Bid:      "B|{price}|{order_id}|{quantity}|{sequence}"
//   Summary:  "S|{total_orders}|{bid_levels}|{ask_levels}"

#include "order_book.hpp"
#include <vector>
#include <string>
#include <sstream>
#include <iostream>

namespace ob {

// ── Replay result: captured output of one run ──────
struct ReplayResult {
    std::vector<std::string> trade_log;
    std::string              book_snapshot;
};

// ── Serialize a TradeEvent to canonical format ─────
inline std::string serializeTrade(const TradeEvent& t) {
    std::ostringstream ss;
    ss << "T|" << t.resting_order_id
       << "|"  << t.incoming_order_id
       << "|"  << t.price
       << "|"  << t.quantity;
    return ss.str();
}

// ── Run a single replay pass ───────────────────────
// Creates a fresh OrderBook, processes all events,
// captures trade log and final snapshot.
// Events are passed by const ref — never mutated.
inline ReplayResult runReplay(const std::vector<OrderEvent>& events) {
    ReplayResult result;
    OrderBook book;

    // Capture every trade via callback
    book.onTrade([&](const TradeEvent& t) {
        result.trade_log.push_back(serializeTrade(t));
    });

    // Process all events — const ref, no mutation
    for (const auto& event : events) {
        book.processEvent(event);
    }

    // Capture final book state
    result.book_snapshot = book.snapshot();

    return result;
}

// ── Compare two replay results — exact match ───────
// Returns true if identical. On mismatch, prints
// first divergence to the report stream.
inline bool compareReplays(
    const ReplayResult& a,
    const ReplayResult& b,
    std::ostream& report)
{
    bool identical = true;

    // ── Trade log comparison ───────────────────────
    if (a.trade_log.size() != b.trade_log.size()) {
        report << "DRIFT: Trade log size mismatch\n"
               << "  Run A: " << a.trade_log.size() << " trades\n"
               << "  Run B: " << b.trade_log.size() << " trades\n";
        identical = false;
    }

    size_t trade_count = std::min(a.trade_log.size(), b.trade_log.size());
    for (size_t i = 0; i < trade_count; ++i) {
        if (a.trade_log[i] != b.trade_log[i]) {
            report << "DRIFT: Trade log divergence at index " << i << "\n"
                   << "  Run A: " << a.trade_log[i] << "\n"
                   << "  Run B: " << b.trade_log[i] << "\n";
            identical = false;
            break;  // report first divergence only
        }
    }

    // ── Book snapshot comparison ───────────────────
    if (a.book_snapshot != b.book_snapshot) {
        report << "DRIFT: Book snapshot mismatch\n";

        // Find first differing line
        std::istringstream sa(a.book_snapshot);
        std::istringstream sb(b.book_snapshot);
        std::string line_a, line_b;
        int line_num = 0;
        while (std::getline(sa, line_a)) {
            line_num++;
            if (!std::getline(sb, line_b)) {
                report << "  Line " << line_num << ": Run B has fewer lines\n"
                       << "  Run A: " << line_a << "\n";
                break;
            }
            if (line_a != line_b) {
                report << "  Line " << line_num << ":\n"
                       << "  Run A: " << line_a << "\n"
                       << "  Run B: " << line_b << "\n";
                break;
            }
        }
        if (std::getline(sb, line_b)) {
            report << "  Run B has more lines than Run A\n";
        }
        identical = false;
    }

    if (identical) {
        report << "REPLAY OK: Trade log (" << a.trade_log.size()
               << " trades) and book snapshot are byte-identical.\n";
    }

    return identical;
}

// ── Full determinism verification ──────────────────
// Runs the same event stream twice and compares.
inline bool verifyDeterminism(
    const std::vector<OrderEvent>& events,
    std::ostream& report)
{
    auto result_a = runReplay(events);
    auto result_b = runReplay(events);
    return compareReplays(result_a, result_b, report);
}

} // namespace ob
