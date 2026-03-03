#include "engine_snapshot.hpp"
#include "concurrent_ingestion.hpp"
#include "cli.hpp"

#include <iostream>
#include <thread>
#include <vector>
#include <cassert>
#include <functional>
#include <atomic>
#include <sstream>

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

#define ASSERT_TRUE(x) \
    if (!(x)) throw std::runtime_error( \
        std::string(__FILE__) + ":" + std::to_string(__LINE__) + "  " + #x)

#define ASSERT_EQ(a, b) \
    if ((a) != (b)) throw std::runtime_error( \
        std::string(__FILE__) + ":" + std::to_string(__LINE__) + \
        "  expected " + std::to_string(b) + " got " + std::to_string(a))

#define ASSERT_STR_EQ(a, b) \
    if ((a) != (b)) throw std::runtime_error( \
        std::string(__FILE__) + ":" + std::to_string(__LINE__) + \
        "  string mismatch")

// ════════════════════════════════════════════════════
//  STEP 1: Snapshot View Model
// ════════════════════════════════════════════════════

TEST(test_snapshot_basic) {
    ob::OrderBook book;

    book.addOrder(ob::Order(1, ob::Side::Buy, ob::OrderType::Limit, 100, 50));
    book.addOrder(ob::Order(2, ob::Side::Buy, ob::OrderType::Limit, 100, 30));
    book.addOrder(ob::Order(3, ob::Side::Sell, ob::OrderType::Limit, 105, 40));

    std::vector<ob::TradeView> no_trades;
    auto snap = ob::buildSnapshot(book, no_trades, 3, 0, 0, 1);

    ASSERT_EQ(snap->bids.size(), (size_t)1);
    ASSERT_EQ(snap->asks.size(), (size_t)1);
    ASSERT_EQ(snap->bids[0].price, (int64_t)100);
    ASSERT_EQ(snap->bids[0].total_quantity, (uint64_t)80);
    ASSERT_EQ(snap->bids[0].order_count, (uint64_t)2);
    ASSERT_EQ(snap->asks[0].price, (int64_t)105);
    ASSERT_EQ(snap->asks[0].total_quantity, (uint64_t)40);
    ASSERT_EQ(snap->metrics.events_processed, (uint64_t)3);
    ASSERT_EQ(snap->metrics.bid_levels, (uint64_t)1);
    ASSERT_EQ(snap->metrics.ask_levels, (uint64_t)1);
    ASSERT_EQ(snap->metrics.total_orders, (uint64_t)3);
    ASSERT_EQ(snap->snapshot_seq, (uint64_t)1);
}

TEST(test_snapshot_multi_level) {
    ob::OrderBook book;

    book.addOrder(ob::Order(1, ob::Side::Buy, ob::OrderType::Limit, 100, 10));
    book.addOrder(ob::Order(2, ob::Side::Buy, ob::OrderType::Limit, 99, 20));
    book.addOrder(ob::Order(3, ob::Side::Buy, ob::OrderType::Limit, 98, 30));
    book.addOrder(ob::Order(4, ob::Side::Sell, ob::OrderType::Limit, 105, 15));
    book.addOrder(ob::Order(5, ob::Side::Sell, ob::OrderType::Limit, 106, 25));

    std::vector<ob::TradeView> no_trades;
    auto snap = ob::buildSnapshot(book, no_trades, 5, 0, 0, 2);

    ASSERT_EQ(snap->bids.size(), (size_t)3);
    ASSERT_EQ(snap->asks.size(), (size_t)2);

    ASSERT_EQ(snap->bids[0].price, (int64_t)100);
    ASSERT_EQ(snap->bids[1].price, (int64_t)99);
    ASSERT_EQ(snap->bids[2].price, (int64_t)98);

    ASSERT_EQ(snap->asks[0].price, (int64_t)105);
    ASSERT_EQ(snap->asks[1].price, (int64_t)106);
}

TEST(test_snapshot_with_trades) {
    ob::OrderBook book;

    book.addOrder(ob::Order(1, ob::Side::Buy, ob::OrderType::Limit, 100, 50));
    book.addOrder(ob::Order(2, ob::Side::Sell, ob::OrderType::Limit, 100, 30));

    std::vector<ob::TradeView> trades;
    trades.push_back({1, 2, 100, 30});

    auto snap = ob::buildSnapshot(book, trades, 2, 1, 0, 3);

    ASSERT_EQ(snap->recent_trades.size(), (size_t)1);
    ASSERT_EQ(snap->recent_trades[0].resting_id, (uint64_t)1);
    ASSERT_EQ(snap->recent_trades[0].incoming_id, (uint64_t)2);
    ASSERT_EQ(snap->recent_trades[0].price, (int64_t)100);
    ASSERT_EQ(snap->recent_trades[0].quantity, (uint64_t)30);
    ASSERT_EQ(snap->metrics.trades_executed, (uint64_t)1);
}

TEST(test_snapshot_empty_book) {
    ob::OrderBook book;
    std::vector<ob::TradeView> no_trades;
    auto snap = ob::buildSnapshot(book, no_trades, 0, 0, 0, 0);

    ASSERT_EQ(snap->bids.size(), (size_t)0);
    ASSERT_EQ(snap->asks.size(), (size_t)0);
    ASSERT_EQ(snap->metrics.total_orders, (uint64_t)0);
}

// ════════════════════════════════════════════════════
//  STEP 2: Snapshot Publisher (lock-free)
// ════════════════════════════════════════════════════

TEST(test_publisher_basic) {
    ob::SnapshotPublisher pub;
    ASSERT_TRUE(!pub.hasSnapshot());

    auto snap = std::make_shared<const ob::EngineSnapshot>();
    pub.publish(snap);
    ASSERT_TRUE(pub.hasSnapshot());

    auto read = pub.read();
    ASSERT_TRUE(read != nullptr);
}

TEST(test_publisher_latest_wins) {
    ob::SnapshotPublisher pub;

    auto s1 = std::make_shared<ob::EngineSnapshot>();
    s1->snapshot_seq = 1;
    pub.publish(s1);

    auto s2 = std::make_shared<ob::EngineSnapshot>();
    s2->snapshot_seq = 2;
    pub.publish(s2);

    auto read = pub.read();
    ASSERT_EQ(read->snapshot_seq, (uint64_t)2);
}

TEST(test_publisher_concurrent_read) {
    ob::SnapshotPublisher pub;
    std::atomic<bool> stop{false};
    std::atomic<uint64_t> max_seen{0};

    auto writer = std::thread([&]() {
        for (uint64_t i = 1; i <= 100000; ++i) {
            auto s = std::make_shared<ob::EngineSnapshot>();
            s->snapshot_seq = i;
            pub.publish(s);
        }
        stop.store(true, std::memory_order_release);
    });

    auto reader = std::thread([&]() {
        uint64_t last_seq = 0;
        while (!stop.load(std::memory_order_acquire)) {
            auto snap = pub.read();
            if (snap) {
                if (snap->snapshot_seq < last_seq) {
                    throw std::runtime_error("Non-monotonic snapshot!");
                }
                last_seq = snap->snapshot_seq;
                uint64_t cur = max_seen.load(std::memory_order_relaxed);
                if (last_seq > cur)
                    max_seen.store(last_seq, std::memory_order_relaxed);
            }
        }
        auto snap = pub.read();
        if (snap && snap->snapshot_seq > last_seq)
            max_seen.store(snap->snapshot_seq, std::memory_order_relaxed);
    });

    writer.join();
    reader.join();

    ASSERT_TRUE(max_seen.load() > 0);
}

// ════════════════════════════════════════════════════
//  STEP 3: Trade Stream (SPSC, drop-oldest)
// ════════════════════════════════════════════════════

TEST(test_tradestream_basic) {
    ob::TradeStream<8> ts;
    ob::TradeView tv{1, 2, 100, 50};
    ts.push(tv);

    ob::TradeView out;
    ASSERT_TRUE(ts.pop(out));
    ASSERT_EQ(out.resting_id, (uint64_t)1);
    ASSERT_EQ(out.incoming_id, (uint64_t)2);
}

TEST(test_tradestream_empty_pop) {
    ob::TradeStream<4> ts;
    ob::TradeView out;
    ASSERT_TRUE(!ts.pop(out));
}

TEST(test_tradestream_fill_and_drain) {
    ob::TradeStream<4> ts;
    for (uint64_t i = 0; i < 4; ++i) {
        ts.push({i, i + 100, static_cast<int64_t>(i * 10), i + 1});
    }
    ASSERT_EQ(ts.available(), (size_t)4);

    for (uint64_t i = 0; i < 4; ++i) {
        ob::TradeView out;
        ASSERT_TRUE(ts.pop(out));
        ASSERT_EQ(out.resting_id, i);
    }
    ASSERT_EQ(ts.available(), (size_t)0);
}

TEST(test_tradestream_drop_oldest) {
    ob::TradeStream<4> ts;

    for (uint64_t i = 0; i < 8; ++i) {
        ts.push({i, 0, 0, 0});
    }

    ASSERT_EQ(ts.available(), (size_t)4);

    ob::TradeView out;
    ASSERT_TRUE(ts.pop(out));
    ASSERT_EQ(out.resting_id, (uint64_t)4);

    ASSERT_TRUE(ts.pop(out));
    ASSERT_EQ(out.resting_id, (uint64_t)5);

    ASSERT_TRUE(ts.pop(out));
    ASSERT_EQ(out.resting_id, (uint64_t)6);

    ASSERT_TRUE(ts.pop(out));
    ASSERT_EQ(out.resting_id, (uint64_t)7);

    ASSERT_TRUE(!ts.pop(out));
}

TEST(test_tradestream_total_pushed) {
    ob::TradeStream<4> ts;
    for (uint64_t i = 0; i < 100; ++i) {
        ts.push({i, 0, 0, 0});
    }
    ASSERT_EQ(ts.total_pushed(), (size_t)100);
}

// ════════════════════════════════════════════════════
//  STEP 5: Safety Audit
// ════════════════════════════════════════════════════

TEST(test_safety_determinism_preserved) {
    auto events = ob::generateSyntheticEvents(1, 500);
    auto baseline = ob::runEvents(events);

    // Run with snapshot building after each event
    ob::OrderBook book;
    std::vector<ob::TradeView> recent_trades;
    ob::SnapshotPublisher pub;
    uint64_t trade_count = 0;

    std::ostringstream trade_log;
    book.onTrade([&](const ob::TradeEvent& t) {
        trade_count++;
        recent_trades.push_back({t.resting_order_id, t.incoming_order_id,
                                 static_cast<int64_t>(t.price), t.quantity});
        if (recent_trades.size() > 100) {
            recent_trades.erase(recent_trades.begin());
        }
        trade_log << ob::formatTrade(t) << "\n";
    });

    for (size_t i = 0; i < events.size(); ++i) {
        book.processEvent(events[i]);
        auto snap = ob::buildSnapshot(book, recent_trades, i + 1, trade_count, 0, i + 1);
        pub.publish(snap);
    }

    ASSERT_STR_EQ(trade_log.str(), baseline.trade_log);
    ASSERT_STR_EQ(book.snapshot(), baseline.snapshot);
}

TEST(test_safety_regression_unchanged) {
    auto parsed = ob::parseEventFile("tests/regression_events.txt");
    ASSERT_TRUE(parsed.error.empty());

    auto baseline = ob::runEvents(parsed.events);

    ob::OrderBook book;
    std::vector<ob::TradeView> trades;
    ob::SnapshotPublisher pub;
    uint64_t tc = 0;

    std::ostringstream trade_log;
    book.onTrade([&](const ob::TradeEvent& t) {
        tc++;
        trades.push_back({t.resting_order_id, t.incoming_order_id,
                          static_cast<int64_t>(t.price), t.quantity});
        trade_log << ob::formatTrade(t) << "\n";
    });

    for (size_t i = 0; i < parsed.events.size(); ++i) {
        book.processEvent(parsed.events[i]);
        auto snap = ob::buildSnapshot(book, trades, i + 1, tc, 0, i + 1);
        pub.publish(snap);
    }

    ASSERT_STR_EQ(trade_log.str(), baseline.trade_log);
}

TEST(test_safety_replay_stable) {
    auto events = ob::generateSyntheticEvents(1, 200);

    std::ostringstream report;
    bool ok = ob::verifyDeterminism(events, report);
    ASSERT_TRUE(ok);
}

TEST(test_safety_concurrent_with_snapshot) {
    auto events = ob::generateSyntheticEvents(1, 1000);
    auto result = ob::runConcurrent(events, 1);
    ASSERT_EQ(result.events_processed, (size_t)1000);

    auto baseline = ob::runEvents(events);
    ASSERT_STR_EQ(result.trade_log, baseline.trade_log);
}

// ── Main ───────────────────────────────────────────
int main() {
    std::cout << "\n⚡ Engine Snapshot Layer — Safety Audit\n\n";

    std::cout << "\n────────────────────────────────\n";
    std::cout << "  Passed: " << tests_passed << "\n";
    std::cout << "  Failed: " << tests_failed << "\n";
    std::cout << "────────────────────────────────\n";

    return tests_failed > 0 ? 1 : 0;
}
