#include "order_book.hpp"
#include <iostream>
#include <cassert>
#include <string>

// ── Simple test framework ──────────────────────────
static int tests_passed = 0;
static int tests_failed = 0;

#define TEST(name) \
    void name(); \
    struct name##_register { name##_register() { run(#name, name); } } name##_instance; \
    void name()

static void run(const char* name, void (*fn)()) {
    try {
        fn();
        std::cout << "  ✓ " << name << "\n";
        tests_passed++;
    } catch (const std::exception& e) {
        std::cout << "  ✗ " << name << " — " << e.what() << "\n";
        tests_failed++;
    }
}

#define ASSERT_EQ(a, b) \
    if ((a) != (b)) throw std::runtime_error( \
        std::string(__FILE__) + ":" + std::to_string(__LINE__) + \
        "  expected " + std::to_string(b) + " got " + std::to_string(a))

#define ASSERT_TRUE(x) \
    if (!(x)) throw std::runtime_error( \
        std::string(__FILE__) + ":" + std::to_string(__LINE__) + "  assertion failed")

#define ASSERT_FALSE(x) ASSERT_TRUE(!(x))

// ────────────────────────────────────────────────────
//  Tests
// ────────────────────────────────────────────────────

TEST(test_empty_book) {
    ob::OrderBook book;
    ASSERT_FALSE(book.getBestBid().has_value());
    ASSERT_FALSE(book.getBestAsk().has_value());
    ASSERT_EQ(book.totalOrderCount(), (size_t)0);
}

TEST(test_add_single_bid) {
    ob::OrderBook book;
    book.addOrder({ 1, ob::Side::Buy, ob::OrderType::Limit, 100, 10 });
    ASSERT_TRUE(book.getBestBid().has_value());
    ASSERT_EQ(book.getBestBid().value(), (ob::Price)100);
    ASSERT_EQ(book.totalOrderCount(), (size_t)1);
}

TEST(test_add_single_ask) {
    ob::OrderBook book;
    book.addOrder({ 1, ob::Side::Sell, ob::OrderType::Limit, 200, 10 });
    ASSERT_TRUE(book.getBestAsk().has_value());
    ASSERT_EQ(book.getBestAsk().value(), (ob::Price)200);
}

TEST(test_no_match_when_spread_exists) {
    ob::OrderBook book;
    book.addOrder({ 1, ob::Side::Buy,  ob::OrderType::Limit, 100, 10 });
    book.addOrder({ 2, ob::Side::Sell, ob::OrderType::Limit, 200, 10 });
    ASSERT_EQ(book.totalOrderCount(), (size_t)2);
    ASSERT_EQ(book.getBestBid().value(), (ob::Price)100);
    ASSERT_EQ(book.getBestAsk().value(), (ob::Price)200);
}

TEST(test_exact_match) {
    ob::OrderBook book;
    book.addOrder({ 1, ob::Side::Sell, ob::OrderType::Limit, 100, 10 });
    auto trades = book.addOrder({ 2, ob::Side::Buy, ob::OrderType::Limit, 100, 10 });
    ASSERT_EQ(trades.size(), (size_t)1);
    ASSERT_EQ(trades[0].price, (ob::Price)100);
    ASSERT_EQ(trades[0].quantity, (ob::Quantity)10);
    ASSERT_EQ(trades[0].resting_order_id, (ob::OrderId)1);   // sell was resting
    ASSERT_EQ(trades[0].incoming_order_id, (ob::OrderId)2);   // buy is incoming
    ASSERT_EQ(book.totalOrderCount(), (size_t)0);
}

TEST(test_partial_fill_incoming) {
    ob::OrderBook book;
    book.addOrder({ 1, ob::Side::Sell, ob::OrderType::Limit, 100, 50 });
    auto trades = book.addOrder({ 2, ob::Side::Buy, ob::OrderType::Limit, 100, 30 });
    ASSERT_EQ(trades.size(), (size_t)1);
    ASSERT_EQ(trades[0].quantity, (ob::Quantity)30);
    ASSERT_EQ(book.totalOrderCount(), (size_t)1);
}

TEST(test_partial_fill_resting) {
    ob::OrderBook book;
    book.addOrder({ 1, ob::Side::Sell, ob::OrderType::Limit, 100, 30 });
    auto trades = book.addOrder({ 2, ob::Side::Buy, ob::OrderType::Limit, 100, 50 });
    ASSERT_EQ(trades.size(), (size_t)1);
    ASSERT_EQ(trades[0].quantity, (ob::Quantity)30);
    ASSERT_EQ(book.totalOrderCount(), (size_t)1);
    ASSERT_TRUE(book.getBestBid().has_value());
    ASSERT_EQ(book.getBestBid().value(), (ob::Price)100);
}

TEST(test_multi_level_sweep) {
    ob::OrderBook book;
    book.addOrder({ 1, ob::Side::Sell, ob::OrderType::Limit, 100, 10 });
    book.addOrder({ 2, ob::Side::Sell, ob::OrderType::Limit, 101, 20 });
    book.addOrder({ 3, ob::Side::Sell, ob::OrderType::Limit, 102, 30 });
    auto trades = book.addOrder({ 4, ob::Side::Buy, ob::OrderType::Limit, 102, 40 });
    ASSERT_EQ(trades.size(), (size_t)3);
    // Price priority: 100 first, then 101, then 102
    ASSERT_EQ(trades[0].price, (ob::Price)100);
    ASSERT_EQ(trades[0].quantity, (ob::Quantity)10);
    ASSERT_EQ(trades[0].resting_order_id, (ob::OrderId)1);
    ASSERT_EQ(trades[1].price, (ob::Price)101);
    ASSERT_EQ(trades[1].quantity, (ob::Quantity)20);
    ASSERT_EQ(trades[1].resting_order_id, (ob::OrderId)2);
    ASSERT_EQ(trades[2].price, (ob::Price)102);
    ASSERT_EQ(trades[2].quantity, (ob::Quantity)10);
    ASSERT_EQ(trades[2].resting_order_id, (ob::OrderId)3);
    // 20 left resting at 102
    ASSERT_EQ(book.totalOrderCount(), (size_t)1);
}

TEST(test_fifo_within_price_level) {
    ob::OrderBook book;
    book.addOrder({ 1, ob::Side::Sell, ob::OrderType::Limit, 100, 10 });
    book.addOrder({ 2, ob::Side::Sell, ob::OrderType::Limit, 100, 10 });
    book.addOrder({ 3, ob::Side::Sell, ob::OrderType::Limit, 100, 10 });
    auto trades = book.addOrder({ 4, ob::Side::Buy, ob::OrderType::Limit, 100, 10 });
    ASSERT_EQ(trades.size(), (size_t)1);
    ASSERT_EQ(trades[0].resting_order_id, (ob::OrderId)1);  // FIFO: order 1 first
    ASSERT_EQ(book.totalOrderCount(), (size_t)2);
}

TEST(test_cancel_order) {
    ob::OrderBook book;
    book.addOrder({ 1, ob::Side::Buy, ob::OrderType::Limit, 100, 10 });
    book.addOrder({ 2, ob::Side::Buy, ob::OrderType::Limit, 100, 20 });
    ASSERT_EQ(book.totalOrderCount(), (size_t)2);

    bool cancelled = book.cancelOrder(1);
    ASSERT_TRUE(cancelled);
    ASSERT_EQ(book.totalOrderCount(), (size_t)1);
}

TEST(test_cancel_nonexistent) {
    ob::OrderBook book;
    bool cancelled = book.cancelOrder(999);
    ASSERT_FALSE(cancelled);
}

TEST(test_cancel_already_filled) {
    ob::OrderBook book;
    book.addOrder({ 1, ob::Side::Sell, ob::OrderType::Limit, 100, 10 });
    book.addOrder({ 2, ob::Side::Buy,  ob::OrderType::Limit, 100, 10 });
    bool cancelled = book.cancelOrder(1);
    ASSERT_FALSE(cancelled);
}

TEST(test_best_bid_ask_update) {
    ob::OrderBook book;
    book.addOrder({ 1, ob::Side::Buy, ob::OrderType::Limit, 100, 10 });
    book.addOrder({ 2, ob::Side::Buy, ob::OrderType::Limit, 110, 10 });
    ASSERT_EQ(book.getBestBid().value(), (ob::Price)110);

    book.cancelOrder(2);
    ASSERT_EQ(book.getBestBid().value(), (ob::Price)100);
}

TEST(test_process_event_add) {
    ob::OrderBook book;
    ob::Order o{ 1, ob::Side::Buy, ob::OrderType::Limit, 100, 10 };
    book.processEvent(ob::OrderEvent::add(o));
    ASSERT_EQ(book.totalOrderCount(), (size_t)1);
}

TEST(test_process_event_cancel) {
    ob::OrderBook book;
    ob::Order o{ 1, ob::Side::Buy, ob::OrderType::Limit, 100, 10 };
    book.processEvent(ob::OrderEvent::add(o));
    book.processEvent(ob::OrderEvent::cancel(1));
    ASSERT_EQ(book.totalOrderCount(), (size_t)0);
}

TEST(test_sequence_monotonic) {
    // Verify that sequence numbers are strictly monotonic
    ob::OrderBook book;
    // We can't directly read sequence from outside, but we can verify
    // that replay determinism holds: same input → same trades
    auto trades1 = [&]() {
        ob::OrderBook b;
        b.addOrder({ 1, ob::Side::Sell, ob::OrderType::Limit, 100, 10 });
        b.addOrder({ 2, ob::Side::Sell, ob::OrderType::Limit, 100, 5 });
        return b.addOrder({ 3, ob::Side::Buy, ob::OrderType::Limit, 100, 12 });
    }();

    auto trades2 = [&]() {
        ob::OrderBook b;
        b.addOrder({ 1, ob::Side::Sell, ob::OrderType::Limit, 100, 10 });
        b.addOrder({ 2, ob::Side::Sell, ob::OrderType::Limit, 100, 5 });
        return b.addOrder({ 3, ob::Side::Buy, ob::OrderType::Limit, 100, 12 });
    }();

    // Bitwise identical trade logs
    ASSERT_EQ(trades1.size(), trades2.size());
    for (size_t i = 0; i < trades1.size(); ++i) {
        ASSERT_EQ(trades1[i].resting_order_id, trades2[i].resting_order_id);
        ASSERT_EQ(trades1[i].incoming_order_id, trades2[i].incoming_order_id);
        ASSERT_EQ(trades1[i].price, trades2[i].price);
        ASSERT_EQ(trades1[i].quantity, trades2[i].quantity);
    }
}

TEST(test_deterministic_multi_level) {
    // The spec's example: Ask1: 100@10, Ask2: 100@5, Ask3: 101@7
    // Incoming Buy: 101@20
    // Expected: fills ask1 (10), ask2 (5) at price 100, then ask3 (5 of 7) at 101
    ob::OrderBook book;
    book.addOrder({ 1, ob::Side::Sell, ob::OrderType::Limit, 100, 10 });
    book.addOrder({ 2, ob::Side::Sell, ob::OrderType::Limit, 100,  5 });
    book.addOrder({ 3, ob::Side::Sell, ob::OrderType::Limit, 101,  7 });

    auto trades = book.addOrder({ 4, ob::Side::Buy, ob::OrderType::Limit, 101, 20 });

    ASSERT_EQ(trades.size(), (size_t)3);

    // Trade 1: resting=1, price=100, qty=10
    ASSERT_EQ(trades[0].resting_order_id, (ob::OrderId)1);
    ASSERT_EQ(trades[0].incoming_order_id, (ob::OrderId)4);
    ASSERT_EQ(trades[0].price, (ob::Price)100);
    ASSERT_EQ(trades[0].quantity, (ob::Quantity)10);

    // Trade 2: resting=2, price=100, qty=5
    ASSERT_EQ(trades[1].resting_order_id, (ob::OrderId)2);
    ASSERT_EQ(trades[1].incoming_order_id, (ob::OrderId)4);
    ASSERT_EQ(trades[1].price, (ob::Price)100);
    ASSERT_EQ(trades[1].quantity, (ob::Quantity)5);

    // Trade 3: resting=3, price=101, qty=5 (only 5 of 7 consumed)
    ASSERT_EQ(trades[2].resting_order_id, (ob::OrderId)3);
    ASSERT_EQ(trades[2].incoming_order_id, (ob::OrderId)4);
    ASSERT_EQ(trades[2].price, (ob::Price)101);
    ASSERT_EQ(trades[2].quantity, (ob::Quantity)5);

    // Remainder: 2 qty of order 3 still resting at 101
    ASSERT_EQ(book.totalOrderCount(), (size_t)1);
    ASSERT_TRUE(book.getBestAsk().has_value());
    ASSERT_EQ(book.getBestAsk().value(), (ob::Price)101);
}

// ────────────────────────────────────────────────────
//  Cancellation Edge Case Tests
// ────────────────────────────────────────────────────

TEST(test_cancel_partial_fill_then_cancel) {
    // Scenario A: partial fill reduces qty, then cancel removes remainder
    ob::OrderBook book;
    book.addOrder({ 1, ob::Side::Buy, ob::OrderType::Limit, 100, 10 });
    auto trades = book.addOrder({ 2, ob::Side::Sell, ob::OrderType::Limit, 100, 5 });

    // Verify partial fill occurred
    ASSERT_EQ(trades.size(), (size_t)1);
    ASSERT_EQ(trades[0].resting_order_id, (ob::OrderId)1);
    ASSERT_EQ(trades[0].quantity, (ob::Quantity)5);
    ASSERT_EQ(book.totalOrderCount(), (size_t)1);  // O₁ still resting with qty=5

    // Cancel the partially-filled order
    bool cancelled = book.cancelOrder(1);
    ASSERT_TRUE(cancelled);
    ASSERT_EQ(book.totalOrderCount(), (size_t)0);
    ASSERT_FALSE(book.getBestBid().has_value());  // book completely empty
    ASSERT_EQ(book.bidLevelCount(), (size_t)0);   // no empty levels lingering
}

TEST(test_cancel_sole_order_at_level) {
    // Scenario B: cancel the only order at a price level → level removed
    ob::OrderBook book;
    book.addOrder({ 1, ob::Side::Buy, ob::OrderType::Limit, 100, 10 });
    ASSERT_EQ(book.bidLevelCount(), (size_t)1);

    book.cancelOrder(1);
    ASSERT_EQ(book.bidLevelCount(), (size_t)0);     // price level removed
    ASSERT_EQ(book.totalOrderCount(), (size_t)0);   // index cleaned
    ASSERT_FALSE(book.getBestBid().has_value());     // no best bid
}

TEST(test_cancel_nonexistent_no_mutation) {
    // Scenario C: cancel an ID that was never submitted
    ob::OrderBook book;
    book.addOrder({ 1, ob::Side::Buy, ob::OrderType::Limit, 100, 10 });

    // Snapshot state before
    size_t count_before = book.totalOrderCount();
    auto bid_before = book.getBestBid();

    bool cancelled = book.cancelOrder(42);
    ASSERT_FALSE(cancelled);

    // State must be identical
    ASSERT_EQ(book.totalOrderCount(), count_before);
    ASSERT_EQ(book.getBestBid().value(), bid_before.value());
}

TEST(test_cancel_fully_filled_is_noop) {
    // Scenario D: cancel after full match → no-op
    ob::OrderBook book;
    book.addOrder({ 1, ob::Side::Buy,  ob::OrderType::Limit, 100, 10 });
    book.addOrder({ 2, ob::Side::Sell, ob::OrderType::Limit, 100, 10 });

    ASSERT_EQ(book.totalOrderCount(), (size_t)0);  // both filled

    // Cancel both — should be no-ops
    ASSERT_FALSE(book.cancelOrder(1));
    ASSERT_FALSE(book.cancelOrder(2));
    ASSERT_EQ(book.totalOrderCount(), (size_t)0);
}

TEST(test_cancel_middle_preserves_fifo) {
    // Cancel O₂ from [O₁, O₂, O₃] — FIFO must be [O₁, O₃]
    ob::OrderBook book;
    book.addOrder({ 1, ob::Side::Sell, ob::OrderType::Limit, 100, 10 });
    book.addOrder({ 2, ob::Side::Sell, ob::OrderType::Limit, 100, 10 });
    book.addOrder({ 3, ob::Side::Sell, ob::OrderType::Limit, 100, 10 });

    book.cancelOrder(2);  // remove middle
    ASSERT_EQ(book.totalOrderCount(), (size_t)2);

    // Match 10 — should fill O₁ (FIFO: O₁ before O₃)
    auto trades = book.addOrder({ 4, ob::Side::Buy, ob::OrderType::Limit, 100, 10 });
    ASSERT_EQ(trades.size(), (size_t)1);
    ASSERT_EQ(trades[0].resting_order_id, (ob::OrderId)1);  // O₁ first, not O₃

    // Match 10 more — should fill O₃
    trades = book.addOrder({ 5, ob::Side::Buy, ob::OrderType::Limit, 100, 10 });
    ASSERT_EQ(trades.size(), (size_t)1);
    ASSERT_EQ(trades[0].resting_order_id, (ob::OrderId)3);  // O₃ next
    ASSERT_EQ(book.totalOrderCount(), (size_t)0);
}

TEST(test_double_cancel_same_id) {
    // Cancel same ID twice — second must be no-op, no crash
    ob::OrderBook book;
    book.addOrder({ 1, ob::Side::Buy, ob::OrderType::Limit, 100, 10 });

    ASSERT_TRUE(book.cancelOrder(1));
    ASSERT_FALSE(book.cancelOrder(1));  // second cancel → no-op
    ASSERT_EQ(book.totalOrderCount(), (size_t)0);
}

TEST(test_cancel_preserves_trade_log_determinism) {
    // Replay determinism: cancel must not alter trade log
    auto run = []() {
        ob::OrderBook book;
        std::vector<ob::TradeEvent> all_trades;

        book.onTrade([&](const ob::TradeEvent& t) {
            all_trades.push_back(t);
        });

        book.addOrder({ 1, ob::Side::Sell, ob::OrderType::Limit, 100, 10 });
        book.addOrder({ 2, ob::Side::Sell, ob::OrderType::Limit, 100, 5 });
        book.addOrder({ 3, ob::Side::Sell, ob::OrderType::Limit, 101, 7 });

        // Partial fill, then cancel remainder
        book.addOrder({ 4, ob::Side::Buy, ob::OrderType::Limit, 100, 8 });
        book.cancelOrder(1);  // cancel partially-filled O₁ (had 10, filled 8, 2 remaining)

        // More trades after the cancel
        book.addOrder({ 5, ob::Side::Buy, ob::OrderType::Limit, 101, 10 });

        return all_trades;
    };

    auto trades1 = run();
    auto trades2 = run();

    // Must be bitwise identical
    ASSERT_EQ(trades1.size(), trades2.size());
    for (size_t i = 0; i < trades1.size(); ++i) {
        ASSERT_EQ(trades1[i].resting_order_id, trades2[i].resting_order_id);
        ASSERT_EQ(trades1[i].incoming_order_id, trades2[i].incoming_order_id);
        ASSERT_EQ(trades1[i].price, trades2[i].price);
        ASSERT_EQ(trades1[i].quantity, trades2[i].quantity);
    }
}

// ── Main ───────────────────────────────────────────
int main() {
    std::cout << "\n⚡ Order Book Engine — Unit Tests\n\n";

    std::cout << "\n────────────────────────────────\n";
    std::cout << "  Passed: " << tests_passed << "\n";
    std::cout << "  Failed: " << tests_failed << "\n";
    std::cout << "────────────────────────────────\n";

    return tests_failed > 0 ? 1 : 0;
}
