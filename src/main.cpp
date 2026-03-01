#include "order_book.hpp"
#include <iostream>

int main() {
    ob::OrderBook book;

    // Register trade callback
    book.onTrade([](const ob::TradeEvent& t) {
        std::cout << t << "\n";
    });

    std::cout << "=== Ultra-Low Latency Order Book Engine ===\n\n";

    // ── Place some resting sell orders (asks) ──────
    book.addOrder({ 1, ob::Side::Sell, ob::OrderType::Limit, 10050, 100 });
    book.addOrder({ 2, ob::Side::Sell, ob::OrderType::Limit, 10050,  50 });
    book.addOrder({ 3, ob::Side::Sell, ob::OrderType::Limit, 10100, 200 });
    book.addOrder({ 4, ob::Side::Sell, ob::OrderType::Limit, 10150,  75 });

    // ── Place some resting buy orders (bids) ───────
    book.addOrder({ 5, ob::Side::Buy, ob::OrderType::Limit, 9950, 150 });
    book.addOrder({ 6, ob::Side::Buy, ob::OrderType::Limit, 9900, 300 });
    book.addOrder({ 7, ob::Side::Buy, ob::OrderType::Limit, 9850, 100 });

    std::cout << "--- Book after resting orders ---\n";
    book.printBook();

    // ── Aggressive buy sweeps into asks ────────────
    std::cout << "--- Incoming BUY 120 @ 10050 (should fill from asks) ---\n";
    auto trades = book.addOrder({ 8, ob::Side::Buy, ob::OrderType::Limit, 10050, 120 });
    std::cout << trades.size() << " trade(s) executed\n";
    book.printBook();

    // ── Cancel an order ────────────────────────────
    std::cout << "--- Cancel order #6 ---\n";
    book.cancelOrder(6);
    book.printBook();

    // ── Aggressive sell sweeps into bids ────────────
    std::cout << "--- Incoming SELL 200 @ 9800 (should sweep bids) ---\n";
    trades = book.addOrder({ 9, ob::Side::Sell, ob::OrderType::Limit, 9800, 200 });
    std::cout << trades.size() << " trade(s) executed\n";
    book.printBook();

    std::cout << "Book state: "
              << book.bidLevelCount() << " bid levels, "
              << book.askLevelCount() << " ask levels, "
              << book.totalOrderCount() << " total orders\n";

    return 0;
}
