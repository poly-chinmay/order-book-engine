#pragma once

// ── Canonical File-Based Input Format ──────────────
//
// Format: one event per line, pipe-delimited, strict.
//
//   ADD|{id}|{side}|{price}|{quantity}
//   CANCEL|{id}
//
// Strict rules:
//   - Case-sensitive: ADD, CANCEL, BUY, SELL (uppercase only)
//   - Pipe delimiter, no spaces around pipes
//   - Comments: lines starting with '#' → skipped
//   - Blank lines → skipped
//   - Trailing \r stripped (handles Windows \r\n)
//   - Zero price/quantity → rejected
//   - Wrong field count → rejected
//   - Unknown action → rejected
//   - Numeric overflow → rejected
//   - Error policy: fail-fast on first bad line
//
// Canonical trade log output:
//   TRADE|{resting_id}|{incoming_id}|{price}|{quantity}
//   - One per line, \n only (no \r)
//   - Integer fields only, no floats
//   - Emission order = matching order = deterministic

#include "order_book.hpp"
#include <vector>
#include <string>
#include <fstream>
#include <sstream>
#include <optional>
#include <iostream>

namespace ob {

// ── Parse result ───────────────────────────────────
struct ParseResult {
    std::vector<OrderEvent> events;
    size_t                  lines_parsed  = 0;
    size_t                  lines_skipped = 0;
    std::string             error;
};

// ── Strip trailing \r (Windows line ending safety) ─
inline void stripCR(std::string& line) {
    if (!line.empty() && line.back() == '\r') {
        line.pop_back();
    }
}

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

// ── Parse a single line (strict) ───────────────────
// Returns nullopt + error string on failure.
// Never throws — all exceptions caught internally.
inline std::optional<OrderEvent> parseLine(const std::string& line, std::string& error) {
    auto parts = splitLine(line, '|');
    if (parts.empty()) {
        error = "empty line after split";
        return std::nullopt;
    }

    if (parts[0] == "ADD") {
        if (parts.size() != 5) {
            error = "ADD requires 5 fields: ADD|id|side|price|qty, got " +
                    std::to_string(parts.size());
            return std::nullopt;
        }

        // Parse ID
        OrderId id;
        try {
            id = std::stoull(parts[1]);
        } catch (...) {
            error = "invalid order id: '" + parts[1] + "'";
            return std::nullopt;
        }

        // Parse side (case-sensitive)
        Side side;
        if (parts[2] == "BUY") side = Side::Buy;
        else if (parts[2] == "SELL") side = Side::Sell;
        else {
            error = "invalid side: '" + parts[2] + "' (must be BUY or SELL)";
            return std::nullopt;
        }

        // Parse price
        Price price;
        try {
            price = std::stoull(parts[3]);
        } catch (...) {
            error = "invalid price: '" + parts[3] + "'";
            return std::nullopt;
        }
        if (price == 0) {
            error = "price must be > 0";
            return std::nullopt;
        }

        // Parse quantity
        Quantity qty;
        try {
            qty = std::stoull(parts[4]);
        } catch (...) {
            error = "invalid quantity: '" + parts[4] + "'";
            return std::nullopt;
        }
        if (qty == 0) {
            error = "quantity must be > 0";
            return std::nullopt;
        }

        return OrderEvent::add(Order{ id, side, OrderType::Limit, price, qty });

    } else if (parts[0] == "CANCEL") {
        if (parts.size() != 2) {
            error = "CANCEL requires 2 fields: CANCEL|id, got " +
                    std::to_string(parts.size());
            return std::nullopt;
        }

        OrderId id;
        try {
            id = std::stoull(parts[1]);
        } catch (...) {
            error = "invalid order id: '" + parts[1] + "'";
            return std::nullopt;
        }

        return OrderEvent::cancel(id);

    } else {
        error = "unknown action: '" + parts[0] + "'";
        return std::nullopt;
    }
}

// ── Parse an entire file ───────────────────────────
// Fail-fast: returns on first malformed line.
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

        // Handle \r\n line endings
        stripCR(line);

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

// ── Canonical trade log format ─────────────────────
// TRADE|resting_id|incoming_id|price|quantity
// One per line, \n only. Integer fields. Deterministic order.
inline std::string formatTrade(const TradeEvent& t) {
    return "TRADE|" + std::to_string(t.resting_order_id)
         + "|" + std::to_string(t.incoming_order_id)
         + "|" + std::to_string(t.price)
         + "|" + std::to_string(t.quantity);
}

// ── Build canonical trade log from events ──────────
// Returns pipe-delimited trade log string.
// Engine core is not modified — this wraps processEvent.
inline std::string buildTradeLog(const std::vector<OrderEvent>& events) {
    OrderBook book;
    std::ostringstream log;

    book.onTrade([&](const TradeEvent& t) {
        log << formatTrade(t) << "\n";
    });

    for (const auto& event : events) {
        book.processEvent(event);
    }

    return log.str();
}

// ── Build trade log and snapshot ───────────────────
struct RunResult {
    std::string trade_log;
    std::string snapshot;
    size_t      trade_count = 0;
    size_t      bid_levels  = 0;
    size_t      ask_levels  = 0;
    size_t      total_orders = 0;
};

inline RunResult runEvents(const std::vector<OrderEvent>& events) {
    RunResult result;
    OrderBook book;
    std::ostringstream log;

    book.onTrade([&](const TradeEvent& t) {
        log << formatTrade(t) << "\n";
        result.trade_count++;
    });

    for (const auto& event : events) {
        book.processEvent(event);
    }

    result.trade_log    = log.str();
    result.snapshot     = book.snapshot();
    result.bid_levels   = book.bidLevelCount();
    result.ask_levels   = book.askLevelCount();
    result.total_orders = book.totalOrderCount();

    return result;
}

} // namespace ob
