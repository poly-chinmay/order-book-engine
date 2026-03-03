#include "cli.hpp"
#include "fuzz.hpp"
#include "replay.hpp"
#include <iostream>
#include <cassert>
#include <string>
#include <sstream>
#include <fstream>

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
        std::string(__FILE__) + ":" + std::to_string(__LINE__) + "  assertion failed: " + #x)

#define ASSERT_EQ(a, b) \
    if ((a) != (b)) throw std::runtime_error( \
        std::string(__FILE__) + ":" + std::to_string(__LINE__) + \
        "  expected " + std::to_string(b) + " got " + std::to_string(a))

#define ASSERT_STR_EQ(a, b) \
    if ((a) != (b)) throw std::runtime_error( \
        std::string(__FILE__) + ":" + std::to_string(__LINE__) + "  string mismatch")

// ────────────────────────────────────────────────────
//  Test 1: Golden Snapshot Regression
//  Compare trade log against expected_trade_log.txt
// ────────────────────────────────────────────────────

TEST(test_golden_snapshot) {
    // Parse regression events
    auto parsed = ob::parseEventFile("tests/regression_events.txt");
    ASSERT_TRUE(parsed.error.empty());

    // Run through engine
    auto result = ob::runEvents(parsed.events);

    // Read expected trade log
    std::ifstream expected_file("tests/expected_trade_log.txt");
    ASSERT_TRUE(expected_file.is_open());
    std::string expected((std::istreambuf_iterator<char>(expected_file)),
                          std::istreambuf_iterator<char>());

    // Exact byte comparison
    ASSERT_STR_EQ(result.trade_log, expected);
}

// ────────────────────────────────────────────────────
//  Test 2: Replay Stability (run twice, compare)
// ────────────────────────────────────────────────────

TEST(test_regression_replay) {
    auto parsed = ob::parseEventFile("tests/regression_events.txt");
    ASSERT_TRUE(parsed.error.empty());

    auto result1 = ob::runEvents(parsed.events);
    auto result2 = ob::runEvents(parsed.events);

    // Trade log must be byte-identical
    ASSERT_STR_EQ(result1.trade_log, result2.trade_log);

    // Snapshot must be byte-identical
    ASSERT_STR_EQ(result1.snapshot, result2.snapshot);

    // Trade count must match
    ASSERT_EQ(result1.trade_count, result2.trade_count);
}

// ────────────────────────────────────────────────────
//  Test 3: Replay via harness (uses replay.hpp)
// ────────────────────────────────────────────────────

TEST(test_regression_replay_harness) {
    auto parsed = ob::parseEventFile("tests/regression_events.txt");
    ASSERT_TRUE(parsed.error.empty());

    std::ostringstream report;
    bool ok = ob::verifyDeterminism(parsed.events, report);
    ASSERT_TRUE(ok);
}

// ────────────────────────────────────────────────────
//  Test 4: Invariant check after regression run
// ────────────────────────────────────────────────────

TEST(test_regression_invariants) {
    auto parsed = ob::parseEventFile("tests/regression_events.txt");
    ASSERT_TRUE(parsed.error.empty());

    ob::OrderBook book;
    for (const auto& event : parsed.events) {
        book.processEvent(event);

        // Check invariants after EVERY event
        std::string violation = ob::checkInvariants(book);
        ASSERT_TRUE(violation.empty());
    }
}

// ────────────────────────────────────────────────────
//  Test 5: Fuzz Smoke Test (5K events, invariant check)
// ────────────────────────────────────────────────────

TEST(test_fuzz_smoke_5k) {
    ob::FuzzConfig cfg;
    cfg.num_events = 5000;
    cfg.seed = 314159;

    auto events = ob::generateFuzzStream(cfg);

    ob::OrderBook book;
    for (const auto& event : events) {
        book.processEvent(event);
    }

    // Final invariant check
    std::string violation = ob::checkInvariants(book);
    ASSERT_TRUE(violation.empty());

    // Replay stability
    std::ostringstream report;
    bool ok = ob::verifyDeterminism(events, report);
    ASSERT_TRUE(ok);
}

// ────────────────────────────────────────────────────
//  Test 6: Serialization format stability
//  Ensures formatTrade produces canonical output
// ────────────────────────────────────────────────────

TEST(test_serialization_format) {
    ob::TradeEvent t;
    t.resting_order_id = 42;
    t.incoming_order_id = 99;
    t.price = 12345;
    t.quantity = 100;

    std::string formatted = ob::formatTrade(t);
    ASSERT_STR_EQ(formatted, std::string("TRADE|42|99|12345|100"));
}

// ── Main ───────────────────────────────────────────
int main() {
    std::cout << "\n⚡ Order Book Engine — Regression & CI Tests\n\n";

    std::cout << "\n────────────────────────────────\n";
    std::cout << "  Passed: " << tests_passed << "\n";
    std::cout << "  Failed: " << tests_failed << "\n";
    std::cout << "────────────────────────────────\n";

    return tests_failed > 0 ? 1 : 0;
}
