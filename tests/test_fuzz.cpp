#include "fuzz.hpp"
#include <iostream>
#include <cassert>
#include <string>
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
        std::string(__FILE__) + ":" + std::to_string(__LINE__) + "  assertion failed")

#define ASSERT_FALSE(x) ASSERT_TRUE(!(x))

#define ASSERT_EQ(a, b) \
    if ((a) != (b)) throw std::runtime_error( \
        std::string(__FILE__) + ":" + std::to_string(__LINE__) + \
        "  expected " + std::to_string(b) + " got " + std::to_string(a))

// ── Helper: run fuzz and assert no violations ──────
static void assertFuzzClean(ob::FuzzConfig cfg, const char* label) {
    auto events = ob::generateFuzzStream(cfg);
    std::ostringstream log;
    auto violation = ob::runFuzz(events, log);

    if (violation.has_value()) {
        std::ostringstream err;
        err << label << " FAILED at event " << violation->event_index << "\n"
            << "  Invariant: " << violation->invariant_name << "\n"
            << "  Detail: " << violation->detail << "\n"
            << "  Snapshot:\n" << violation->last_snapshot;
        throw std::runtime_error(err.str());
    }
}

// ────────────────────────────────────────────────────
//  Invariant Checker Unit Tests
// ────────────────────────────────────────────────────

TEST(test_invariant_checker_clean_book) {
    ob::OrderBook book;
    book.addOrder({ 1, ob::Side::Buy,  ob::OrderType::Limit, 100, 10 });
    book.addOrder({ 2, ob::Side::Sell, ob::OrderType::Limit, 200, 10 });
    std::string result = ob::checkInvariants(book);
    ASSERT_TRUE(result.empty());  // no violations
}

TEST(test_invariant_checker_empty_book) {
    ob::OrderBook book;
    std::string result = ob::checkInvariants(book);
    ASSERT_TRUE(result.empty());  // empty book is valid
}

TEST(test_invariant_checker_after_match) {
    ob::OrderBook book;
    book.addOrder({ 1, ob::Side::Sell, ob::OrderType::Limit, 100, 10 });
    book.addOrder({ 2, ob::Side::Buy,  ob::OrderType::Limit, 100, 10 });
    // Full match — book empty
    std::string result = ob::checkInvariants(book);
    ASSERT_TRUE(result.empty());
}

TEST(test_invariant_checker_after_partial_fill) {
    ob::OrderBook book;
    book.addOrder({ 1, ob::Side::Sell, ob::OrderType::Limit, 100, 10 });
    book.addOrder({ 2, ob::Side::Buy,  ob::OrderType::Limit, 100, 5 });
    // Partial fill — ask still has 5 remaining
    std::string result = ob::checkInvariants(book);
    ASSERT_TRUE(result.empty());
}

// ────────────────────────────────────────────────────
//  Experiment 1 — Long-Run Stability (100,000 events)
// ────────────────────────────────────────────────────

TEST(experiment1_long_run_100k) {
    ob::FuzzConfig cfg;
    cfg.num_events  = 100000;
    cfg.cancel_prob = 0.30;
    cfg.price_min   = 98;
    cfg.price_max   = 102;
    cfg.qty_min     = 1;
    cfg.qty_max     = 50;
    cfg.seed        = 42;

    assertFuzzClean(cfg, "Experiment 1 (100K events)");
}

TEST(experiment1_different_seed) {
    ob::FuzzConfig cfg;
    cfg.num_events  = 50000;
    cfg.seed        = 12345;

    assertFuzzClean(cfg, "Experiment 1 (50K, seed 12345)");
}

// ────────────────────────────────────────────────────
//  Experiment 2 — Same-Price Stress (80% at price 100)
// ────────────────────────────────────────────────────

TEST(experiment2_same_price_stress) {
    // Force narrow price range: all orders at 100
    ob::FuzzConfig cfg;
    cfg.num_events  = 50000;
    cfg.cancel_prob = 0.20;
    cfg.price_min   = 100;
    cfg.price_max   = 100;  // single price!
    cfg.qty_min     = 1;
    cfg.qty_max     = 10;
    cfg.seed        = 777;

    assertFuzzClean(cfg, "Experiment 2 (same-price stress)");
}

TEST(experiment2_two_price_levels) {
    // Two prices — high FIFO stacking at each
    ob::FuzzConfig cfg;
    cfg.num_events  = 50000;
    cfg.cancel_prob = 0.25;
    cfg.price_min   = 100;
    cfg.price_max   = 101;
    cfg.qty_min     = 1;
    cfg.qty_max     = 5;
    cfg.seed        = 888;

    assertFuzzClean(cfg, "Experiment 2 (two-price stress)");
}

// ────────────────────────────────────────────────────
//  Experiment 3 — Sweep Stress
// ────────────────────────────────────────────────────

TEST(experiment3_sweep_stress) {
    // Build book, then sweep with large orders
    std::vector<ob::OrderEvent> events;

    // Phase 1: stack 200 small asks at various prices
    for (ob::OrderId i = 1; i <= 200; ++i) {
        ob::Price price = 100 + (i % 10);  // prices 100-109
        events.push_back(ob::OrderEvent::add(
            ob::Order{ i, ob::Side::Sell, ob::OrderType::Limit, price,
                       static_cast<ob::Quantity>(5 + (i % 7)) }
        ));
    }

    // Phase 2: massive buy sweep
    events.push_back(ob::OrderEvent::add(
        ob::Order{ 1000, ob::Side::Buy, ob::OrderType::Limit, 200, 5000 }
    ));
    // This should clear all 200 asks

    // Phase 3: rebuild
    for (ob::OrderId i = 2001; i <= 2100; ++i) {
        events.push_back(ob::OrderEvent::add(
            ob::Order{ i, ob::Side::Sell, ob::OrderType::Limit,
                       static_cast<ob::Price>(150 + (i % 5)), 10 }
        ));
    }
    for (ob::OrderId i = 3001; i <= 3100; ++i) {
        events.push_back(ob::OrderEvent::add(
            ob::Order{ i, ob::Side::Buy, ob::OrderType::Limit,
                       static_cast<ob::Price>(140 + (i % 5)), 10 }
        ));
    }

    // Run with invariant checking
    std::ostringstream log;
    auto violation = ob::runFuzz(events, log);
    ASSERT_FALSE(violation.has_value());
}

TEST(experiment3_repeated_sweeps) {
    // 3 cycles of build → sweep → verify clean
    std::vector<ob::OrderEvent> events;
    ob::OrderId next_id = 1;

    for (int cycle = 0; cycle < 3; ++cycle) {
        // Stack 50 asks
        for (int j = 0; j < 50; ++j) {
            events.push_back(ob::OrderEvent::add(
                ob::Order{ next_id++, ob::Side::Sell, ob::OrderType::Limit,
                           static_cast<ob::Price>(100 + (j % 5)),
                           static_cast<ob::Quantity>(10) }
            ));
        }
        // Sweep all
        events.push_back(ob::OrderEvent::add(
            ob::Order{ next_id++, ob::Side::Buy, ob::OrderType::Limit, 200, 10000 }
        ));
    }

    std::ostringstream log;
    auto violation = ob::runFuzz(events, log);
    ASSERT_FALSE(violation.has_value());
}

// ────────────────────────────────────────────────────
//  Experiment 4 — Cancel Storm (60% cancel)
// ────────────────────────────────────────────────────

TEST(experiment4_cancel_storm) {
    ob::FuzzConfig cfg;
    cfg.num_events  = 50000;
    cfg.cancel_prob = 0.60;  // 60% cancel!
    cfg.price_min   = 98;
    cfg.price_max   = 102;
    cfg.qty_min     = 1;
    cfg.qty_max     = 20;
    cfg.seed        = 999;

    assertFuzzClean(cfg, "Experiment 4 (cancel storm)");
}

TEST(experiment4_extreme_cancel) {
    ob::FuzzConfig cfg;
    cfg.num_events  = 30000;
    cfg.cancel_prob = 0.80;  // 80% cancel — extreme
    cfg.price_min   = 100;
    cfg.price_max   = 100;
    cfg.qty_min     = 1;
    cfg.qty_max     = 5;
    cfg.seed        = 1337;

    assertFuzzClean(cfg, "Experiment 4 (extreme cancel 80%)");
}

// ────────────────────────────────────────────────────
//  Generator Determinism
// ────────────────────────────────────────────────────

TEST(test_generator_determinism) {
    ob::FuzzConfig cfg;
    cfg.num_events = 1000;
    cfg.seed = 42;

    auto stream_a = ob::generateFuzzStream(cfg);
    auto stream_b = ob::generateFuzzStream(cfg);

    ASSERT_EQ(stream_a.size(), stream_b.size());
    for (size_t i = 0; i < stream_a.size(); ++i) {
        ASSERT_EQ(static_cast<int>(stream_a[i].action),
                  static_cast<int>(stream_b[i].action));
        ASSERT_EQ(stream_a[i].order.id, stream_b[i].order.id);
    }
}

// ── Main ───────────────────────────────────────────
int main() {
    std::cout << "\n⚡ Order Book Engine — Fuzz & Invariant Stress Tests\n\n";

    std::cout << "\n────────────────────────────────\n";
    std::cout << "  Passed: " << tests_passed << "\n";
    std::cout << "  Failed: " << tests_failed << "\n";
    std::cout << "────────────────────────────────\n";

    return tests_failed > 0 ? 1 : 0;
}
