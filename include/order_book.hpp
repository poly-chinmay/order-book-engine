#pragma once

#include "order.hpp"
#include "order_event.hpp"
#include "trade_event.hpp"
#include "order_pool.hpp"

#include <map>
#include <unordered_map>
#include <vector>
#include <optional>
#include <functional>

namespace ob {

// ── OrderBook ──────────────────────────────────────
// A limit order book with price-time priority matching.
//
// Buy side (bids):  sorted highest → lowest  (best bid = highest price)
// Sell side (asks): sorted lowest → highest   (best ask = lowest price)
//
// Within each price level, orders are matched FIFO.
//
// Cache-aware design:
//   - Orders stored in contiguous OrderPool (vector-backed)
//   - Per-level FIFO via intrusive linked list (pool indices)
//   - Zero heap allocs per order in steady state

class OrderBook {
public:
    using TradeCallback = std::function<void(const TradeEvent&)>;

    // Pool-backed price level replaces std::list<Order>
    using PriceLevel = PoolLevel;

    // O(1) lookup: order id → (price, side, pool index)
    struct OrderLocation {
        Price    price;
        Side     side;
        uint32_t pool_idx;
    };

    OrderBook() = default;

    // ── Process an order event (add / cancel) ──────
    void processEvent(const OrderEvent& event);

    // ── Direct operations ──────────────────────────
    std::vector<TradeEvent> addOrder(Order order);
    bool cancelOrder(OrderId id);

    // ── Market data ────────────────────────────────
    std::optional<Price> getBestBid() const;
    std::optional<Price> getBestAsk() const;

    // ── Book state ─────────────────────────────────
    size_t bidLevelCount() const { return bids_.size(); }
    size_t askLevelCount() const { return asks_.size(); }
    size_t totalOrderCount() const { return order_lookup_.size(); }

    // ── Register a callback for each trade ─────────
    void onTrade(TradeCallback cb) { trade_cb_ = std::move(cb); }

    // ── Debug / display ────────────────────────────
    void printBook(int depth = 5) const;

    // ── Deterministic snapshot ──────────────────────
    std::string snapshot() const;

    // ── Const accessors for invariant checking ─────
    const auto& bids() const { return bids_; }
    const auto& asks() const { return asks_; }
    const auto& orderIndex() const { return order_lookup_; }
    const OrderPool& pool() const { return pool_; }

private:
    // Bids: descending price (std::greater → highest first)
    std::map<Price, PriceLevel, std::greater<Price>> bids_;

    // Asks: ascending price (default std::less → lowest first)
    std::map<Price, PriceLevel> asks_;

    // Contiguous order pool — all orders live here
    OrderPool pool_;

    std::unordered_map<OrderId, OrderLocation> order_lookup_;

    // Deterministic sequence counter — strictly monotonic
    Sequence next_seq_ = 0;

    // Optional trade callback
    TradeCallback trade_cb_;

    // ── Internal matching ──────────────────────────
    std::vector<TradeEvent> matchOrder(Order& incoming);
    void insertOrder(Order order);
    void removeOrder(OrderId id);
};

} // namespace ob
