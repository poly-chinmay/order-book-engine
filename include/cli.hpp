#pragma once

// ── Canonical File-Based Input Format ──────────────
//
// Format: one event per line, pipe-delimited.
//
//   ADD|{id}|{side}|{price}|{quantity}
//   CANCEL|{id}
//
// Where:
//   side = BUY | SELL
//   id, price, quantity are positive integers (uint64_t)
//
// Example:
//   ADD|1|SELL|100|10
//   ADD|2|BUY|100|5
//   CANCEL|1
//
// Parsing rules:
//   - Lines starting with '#' are comments (ignored)
//   - Empty lines are ignored
//   - Whitespace is NOT trimmed (must be exact)
//   - Unknown actions produce an error
//   - Parsing is fully deterministic

#include "order_book.hpp"
#include <vector>
#include <string>
#include <fstream>
#include <sstream>
#include <optional>
#include <stdexcept>
#include <iostream>

namespace ob {

// ── Parse result ───────────────────────────────────
struct ParseResult {
    std::vector<OrderEvent> events;
    size_t                  lines_parsed  = 0;
    size_t                  lines_skipped = 0;  // comments + blank
    std::string             error;               // empty if ok
};

// ── Split a line by delimiter ──────────────────────
inline std::vector<std::string> splitLine(const std::string& line, char delim) {
    std::vector<std::string> parts;
    std::istringstream ss(line);
    std::string token;
    while (std::getline(ss, token, delim)) {
        parts.push_back(token);
    }
    return parts;
}

// ── Parse a single line ────────────────────────────
inline std::optional<OrderEvent> parseLine(const std::string& line, std::string& error) {
    auto parts = splitLine(line, '|');
    if (parts.empty()) {
        error = "empty line after split";
        return std::nullopt;
    }

    if (parts[0] == "ADD") {
        if (parts.size() != 5) {
            error = "ADD requires 5 fields: ADD|id|side|price|qty";
            return std::nullopt;
        }

        OrderId id = std::stoull(parts[1]);
        
        Side side;
        if (parts[2] == "BUY") side = Side::Buy;
        else if (parts[2] == "SELL") side = Side::Sell;
        else {
            error = "invalid side: " + parts[2];
            return std::nullopt;
        }

        Price price = std::stoull(parts[3]);
        Quantity qty = std::stoull(parts[4]);

        return OrderEvent::add(Order{ id, side, OrderType::Limit, price, qty });

    } else if (parts[0] == "CANCEL") {
        if (parts.size() != 2) {
            error = "CANCEL requires 2 fields: CANCEL|id";
            return std::nullopt;
        }
        OrderId id = std::stoull(parts[1]);
        return OrderEvent::cancel(id);

    } else {
        error = "unknown action: " + parts[0];
        return std::nullopt;
    }
}

// ── Parse an entire file ───────────────────────────
inline ParseResult parseEventFile(const std::string& path) {
    ParseResult result;
    std::ifstream file(path);

    if (!file.is_open()) {
        result.error = "cannot open file: " + path;
        return result;
    }

    std::string line;
    size_t line_num = 0;
    while (std::getline(file, line)) {
        line_num++;

        // Skip comments and blank lines
        if (line.empty() || line[0] == '#') {
            result.lines_skipped++;
            continue;
        }

        std::string error;
        auto event = parseLine(line, error);
        if (!event.has_value()) {
            result.error = "line " + std::to_string(line_num) + ": " + error;
            return result;
        }

        result.events.push_back(event.value());
        result.lines_parsed++;
    }

    return result;
}

// ── Serialize events to canonical format ───────────
// For writing reproducible input files.
inline std::string serializeEvents(const std::vector<OrderEvent>& events) {
    std::ostringstream ss;
    ss << "# Deterministic event stream\n";
    ss << "# Format: ADD|id|side|price|qty or CANCEL|id\n\n";

    for (const auto& event : events) {
        if (event.action == OrderAction::Add) {
            ss << "ADD|" << event.order.id
               << "|" << (event.order.side == Side::Buy ? "BUY" : "SELL")
               << "|" << event.order.price
               << "|" << event.order.quantity << "\n";
        } else {
            ss << "CANCEL|" << event.order.id << "\n";
        }
    }

    return ss.str();
}

// ── Process a file and produce trade log + snapshot ─
inline void processFile(const std::string& path, std::ostream& out) {
    auto parsed = parseEventFile(path);

    if (!parsed.error.empty()) {
        out << "ERROR: " << parsed.error << "\n";
        return;
    }

    out << "Parsed " << parsed.lines_parsed << " events ("
        << parsed.lines_skipped << " comments/blank)\n\n";

    OrderBook book;
    std::vector<std::string> trade_log;

    book.onTrade([&](const TradeEvent& t) {
        std::ostringstream ts;
        ts << "TRADE resting=" << t.resting_order_id
           << " incoming=" << t.incoming_order_id
           << " price=" << t.price
           << " qty=" << t.quantity;
        trade_log.push_back(ts.str());
        out << "  " << ts.str() << "\n";
    });

    for (const auto& event : parsed.events) {
        book.processEvent(event);
    }

    out << "\n" << trade_log.size() << " trade(s) executed\n";
    out << "Final: " << book.bidLevelCount() << " bid levels, "
        << book.askLevelCount() << " ask levels, "
        << book.totalOrderCount() << " orders\n";

    out << "\n── Snapshot ──\n" << book.snapshot();
}

} // namespace ob
