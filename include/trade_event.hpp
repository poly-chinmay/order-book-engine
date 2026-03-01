#pragma once

#include "types.hpp"
#include <iostream>

namespace ob {

// ── TradeEvent: emitted when two orders match ──────
// Fields follow the spec: resting vs incoming, not buy vs sell.
// Price is always the resting order's price (maker price).
struct TradeEvent {
    OrderId  resting_order_id;
    OrderId  incoming_order_id;
    Price    price;
    Quantity quantity;

    friend std::ostream& operator<<(std::ostream& os, const TradeEvent& t) {
        os << "TRADE  resting=" << t.resting_order_id
           << "  incoming=" << t.incoming_order_id
           << "  price=" << t.price
           << "  qty=" << t.quantity;
        return os;
    }
};

} // namespace ob
