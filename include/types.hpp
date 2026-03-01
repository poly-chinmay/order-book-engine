#pragma once

#include <cstdint>
#include <string>

namespace ob {

// ── Side ───────────────────────────────────────────
enum class Side : uint8_t {
    Buy,
    Sell
};

inline const char* to_string(Side s) {
    return s == Side::Buy ? "BUY" : "SELL";
}

// ── Order Type ─────────────────────────────────────
enum class OrderType : uint8_t {
    Limit,
    Market
};

inline const char* to_string(OrderType t) {
    return t == OrderType::Limit ? "LIMIT" : "MARKET";
}

// ── Type Aliases ───────────────────────────────────
using OrderId  = uint64_t;
using Price    = uint64_t;   // Fixed-point: price * 100 (e.g. $123.45 → 12345)
using Quantity = uint64_t;
using Sequence = uint64_t;   // Strictly monotonic, assigned by OrderBook

} // namespace ob
