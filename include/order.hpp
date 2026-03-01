#pragma once

#include "types.hpp"

namespace ob {

struct Order {
    OrderId   id;
    Side      side;
    OrderType type;
    Price     price;
    Quantity  quantity;
    Sequence  sequence = 0;  // Assigned by OrderBook — strictly monotonic

    Order() = default;

    Order(OrderId id, Side side, OrderType type, Price price, Quantity qty)
        : id(id)
        , side(side)
        , type(type)
        , price(price)
        , quantity(qty)
        , sequence(0)
    {}
};

} // namespace ob
