#include "order_book.hpp"
#include <iostream>
#include <iomanip>
#include <sstream>
#include <algorithm>

namespace ob {

// ── Process event dispatcher ───────────────────────
void OrderBook::processEvent(const OrderEvent& event) {
    switch (event.action) {
        case OrderAction::Add:
            addOrder(event.order);
            break;
        case OrderAction::Cancel:
            cancelOrder(event.order.id);
            break;
    }
}

// ── Add order: assign sequence, match, rest remainder ─
std::vector<TradeEvent> OrderBook::addOrder(Order order) {
    // Assign deterministic, strictly monotonic sequence number.
    // This is the SOLE source of ordering truth.
    order.sequence = ++next_seq_;

    auto trades = matchOrder(order);

    // Fire trade callbacks
    if (trade_cb_) {
        for (const auto& t : trades) {
            trade_cb_(t);
        }
    }

    // If residual quantity remains, rest on the book
    if (order.quantity > 0 && order.type == OrderType::Limit) {
        insertOrder(std::move(order));
    }

    return trades;
}

// ── Cancel an existing order ───────────────────────
bool OrderBook::cancelOrder(OrderId id) {
    auto it = order_lookup_.find(id);
    if (it == order_lookup_.end()) return false;

    removeOrder(id);
    return true;
}

// ── Best bid / ask ─────────────────────────────────
std::optional<Price> OrderBook::getBestBid() const {
    if (bids_.empty()) return std::nullopt;
    return bids_.begin()->first;
}

std::optional<Price> OrderBook::getBestAsk() const {
    if (asks_.empty()) return std::nullopt;
    return asks_.begin()->first;
}

// ────────────────────────────────────────────────────
//  DETERMINISTIC MATCHING LOGIC (POOL-BACKED)
//
//  State transition:  Sₙ + Order → Sₙ₊₁ + TradeEvent[]
//
//  Price priority: enforced by std::map ordering.
//    - asks_: std::less     → begin() = lowest price  (best ask)
//    - bids_: std::greater  → begin() = highest price (best bid)
//
//  Time priority (FIFO): enforced by pool intrusive linked list.
//    - pushBack() on insert → newest at tail
//    - front() on match     → oldest consumed first (head)
//
//  Pool safety:
//    - popFront deallocates to free list, not heap
//    - unlink preserves all other links
//    - Pool indices are stable (vector doesn't invalidate on grow
//      because we never hold raw pointers across grow boundaries)
//
//  Termination: same as before — each iteration fills ≥1 qty
//    or removes a resting order.
// ────────────────────────────────────────────────────

template <typename BookSide>
static std::vector<TradeEvent> matchAgainst(
    Order& incoming, BookSide& opposite, OrderPool& pool,
    std::unordered_map<OrderId, OrderBook::OrderLocation>& order_lookup)
{
    std::vector<TradeEvent> trades;

    while (incoming.quantity > 0 && !opposite.empty()) {
        auto best_level_it = opposite.begin();
        Price resting_price = best_level_it->first;

        // ── Price guard ────────────────────────────
        if (incoming.side == Side::Buy  && resting_price > incoming.price) break;
        if (incoming.side == Side::Sell && resting_price < incoming.price) break;

        auto& level = best_level_it->second;

        // ── FIFO within price level ────────────────
        while (incoming.quantity > 0 && !level.empty()) {
            Order& resting = pool.front(level);

            Quantity fill_qty = std::min(incoming.quantity, resting.quantity);

            // ── Emit TradeEvent ────────────────────
            TradeEvent trade;
            trade.resting_order_id  = resting.id;
            trade.incoming_order_id = incoming.id;
            trade.price             = resting.price;
            trade.quantity          = fill_qty;

            trades.push_back(trade);

            // ── Update quantities ──────────────────
            incoming.quantity -= fill_qty;
            resting.quantity  -= fill_qty;

            // ── Remove fully filled resting order ──
            if (resting.quantity == 0) {
                OrderId filled_id = resting.id;
                uint32_t idx = pool.popFront(level);
                pool.deallocate(idx);
                order_lookup.erase(filled_id);
            }
        }

        // ── Remove empty price level ───────────────
        if (level.empty()) {
            opposite.erase(best_level_it);
        }
    }

    return trades;
}

// ── Dispatch to the correct book side ──────────────
std::vector<TradeEvent> OrderBook::matchOrder(Order& incoming) {
    if (incoming.side == Side::Buy) {
        return matchAgainst(incoming, asks_, pool_, order_lookup_);
    } else {
        return matchAgainst(incoming, bids_, pool_, order_lookup_);
    }
}

// ── Insert a resting order into the book ───────────
// Allocates from pool (zero heap alloc if free slots available),
// links at tail of price level for FIFO.
void OrderBook::insertOrder(Order order) {
    OrderId id = order.id;
    Price   p  = order.price;
    Side    s  = order.side;

    uint32_t idx = pool_.allocate(std::move(order));

    if (s == Side::Buy) {
        auto& level = bids_[p];
        pool_.pushBack(level, idx);
    } else {
        auto& level = asks_[p];
        pool_.pushBack(level, idx);
    }

    order_lookup_[id] = { p, s, idx };
}

// ── Remove an order from the book ──────────────────
// Unlinks from level, deallocates to free list (not heap).
void OrderBook::removeOrder(OrderId id) {
    auto it = order_lookup_.find(id);
    if (it == order_lookup_.end()) return;

    auto& loc = it->second;

    if (loc.side == Side::Buy) {
        auto level_it = bids_.find(loc.price);
        if (level_it != bids_.end()) {
            pool_.unlink(level_it->second, loc.pool_idx);
            pool_.deallocate(loc.pool_idx);
            if (level_it->second.empty()) {
                bids_.erase(level_it);
            }
        }
    } else {
        auto level_it = asks_.find(loc.price);
        if (level_it != asks_.end()) {
            pool_.unlink(level_it->second, loc.pool_idx);
            pool_.deallocate(loc.pool_idx);
            if (level_it->second.empty()) {
                asks_.erase(level_it);
            }
        }
    }

    order_lookup_.erase(it);
}

// ── Print top N levels of the book ─────────────────
void OrderBook::printBook(int depth) const {
    std::cout << "\n╔══════════════════════════════════════╗\n";
    std::cout << "║          ORDER BOOK                  ║\n";
    std::cout << "╠══════════════════════════════════════╣\n";

    // Asks (top = highest, print reversed so lowest is at bottom near spread)
    std::vector<std::pair<Price, Quantity>> ask_levels;
    for (auto it = asks_.begin(); it != asks_.end() && (int)ask_levels.size() < depth; ++it) {
        Quantity total = 0;
        uint32_t idx = it->second.head;
        while (idx != POOL_INVALID) {
            total += pool_[idx].order.quantity;
            idx = pool_[idx].next;
        }
        ask_levels.push_back({ it->first, total });
    }

    for (auto it = ask_levels.rbegin(); it != ask_levels.rend(); ++it) {
        std::cout << "║  ASK  "
                  << std::setw(8) << it->first
                  << "  |  " << std::setw(8) << it->second
                  << "     ║\n";
    }

    std::cout << "║──────────── SPREAD ─────────────────║\n";

    int count = 0;
    for (auto it = bids_.begin(); it != bids_.end() && count < depth; ++it, ++count) {
        Quantity total = 0;
        uint32_t idx = it->second.head;
        while (idx != POOL_INVALID) {
            total += pool_[idx].order.quantity;
            idx = pool_[idx].next;
        }
        std::cout << "║  BID  "
                  << std::setw(8) << it->first
                  << "  |  " << std::setw(8) << total
                  << "     ║\n";
    }

    std::cout << "╚══════════════════════════════════════╝\n\n";
}

// ── Deterministic book state snapshot ──────────────
// Iterates pool linked lists in FIFO order (head → tail).
// Deterministic because pool traversal follows link order,
// which mirrors insertion order.
std::string OrderBook::snapshot() const {
    std::ostringstream ss;

    // Asks: ascending price (lowest first), FIFO within level
    for (const auto& [price, level] : asks_) {
        uint32_t idx = level.head;
        while (idx != POOL_INVALID) {
            const auto& order = pool_[idx].order;
            ss << "A|" << price
               << "|"  << order.id
               << "|"  << order.quantity
               << "|"  << order.sequence << "\n";
            idx = pool_[idx].next;
        }
    }

    // Bids: descending price (highest first), FIFO within level
    for (const auto& [price, level] : bids_) {
        uint32_t idx = level.head;
        while (idx != POOL_INVALID) {
            const auto& order = pool_[idx].order;
            ss << "B|" << price
               << "|"  << order.id
               << "|"  << order.quantity
               << "|"  << order.sequence << "\n";
            idx = pool_[idx].next;
        }
    }

    // Summary line
    ss << "S|" << order_lookup_.size()
       << "|"  << bids_.size()
       << "|"  << asks_.size() << "\n";

    return ss.str();
}

} // namespace ob
