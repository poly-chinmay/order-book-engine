#pragma once

#include "order.hpp"

namespace ob {

// ── Action a user can take ─────────────────────────
enum class OrderAction : uint8_t {
    Add,
    Cancel
};

inline const char* to_string(OrderAction a) {
    switch (a) {
        case OrderAction::Add:    return "ADD";
        case OrderAction::Cancel: return "CANCEL";
        default:                  return "UNKNOWN";
    }
}

// ── OrderEvent: wraps an Order with its action ─────
struct OrderEvent {
    OrderAction action;
    Order       order;

    static OrderEvent add(Order o) {
        return { OrderAction::Add, std::move(o) };
    }

    static OrderEvent cancel(OrderId id) {
        Order o{};
        o.id = id;
        return { OrderAction::Cancel, o };
    }
};

} // namespace ob
