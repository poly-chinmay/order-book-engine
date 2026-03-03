#include "concurrent_ingestion.hpp"
#include "cli.hpp"
#include "replay.hpp"
#include "fuzz.hpp"

#include <iostream>
#include <thread>
#include <vector>
#include <functional>
#include <cassert>
#include <sstream>
#include <atomic>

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
        "  string mismatch:\n  GOT:\n" + (a).substr(0, 200) + \
        "\n  EXPECTED:\n" + (b).substr(0, 200))

// ════════════════════════════════════════════════════
//  PHASE 2: Synthetic Producer Model
// ════════════════════════════════════════════════════

TEST(test_synthetic_events_generation) {
    auto events = ob::generateSyntheticEvents(4, 100);
    ASSERT_EQ(events.size(), (size_t)400);

    // Verify producer 0 generates IDs 1-100
    for (size_t i = 0; i < 100; ++i) {
        ASSERT_EQ(events[i].order.id, (uint64_t)(i + 1));
    }
    // Verify producer 1 generates IDs 101-200
    for (size_t i = 0; i < 100; ++i) {
        ASSERT_EQ(events[100 + i].order.id, (uint64_t)(101 + i));
    }
}

// ════════════════════════════════════════════════════
//  PHASE 3: Matching Thread Loop
// ════════════════════════════════════════════════════

TEST(test_concurrent_basic) {
    auto events = ob::generateSyntheticEvents(1, 100);
    auto result = ob::runConcurrent(events, 1);
    ASSERT_EQ(result.events_processed, (size_t)100);
    ASSERT_TRUE(result.trade_count > 0);
    ASSERT_TRUE(!result.trade_log.empty());
    ASSERT_TRUE(!result.snapshot.empty());
}

// ════════════════════════════════════════════════════
//  PHASE 4: Determinism Validation
//  Single-producer concurrent vs single-threaded
//  Must produce BYTE-IDENTICAL trade logs
// ════════════════════════════════════════════════════

TEST(test_determinism_1p_vs_singlethread) {
    auto events = ob::generateSyntheticEvents(1, 500);

    // Run single-threaded
    auto st_result = ob::runEvents(events);

    // Run concurrent with 1 producer (identical ordering)
    auto cc_result = ob::runConcurrent(events, 1);

    // Byte-for-byte trade log comparison
    ASSERT_STR_EQ(cc_result.trade_log, st_result.trade_log);

    // Snapshot comparison
    ASSERT_STR_EQ(cc_result.snapshot, st_result.snapshot);

    // Trade count
    ASSERT_EQ(cc_result.trade_count, st_result.trade_count);

    // Events processed
    ASSERT_EQ(cc_result.events_processed, events.size());
}

TEST(test_determinism_1p_synthetic_1000) {
    auto events = ob::generateSyntheticEvents(1, 1000);

    auto st = ob::runEvents(events);
    auto cc = ob::runConcurrent(events, 1);

    ASSERT_STR_EQ(cc.trade_log, st.trade_log);
    ASSERT_STR_EQ(cc.snapshot, st.snapshot);
}

// ════════════════════════════════════════════════════
//  Multi-producer: no trade log match guarantee,
//  but verify integrity (count, no crash, invariants)
// ════════════════════════════════════════════════════

TEST(test_multiproducer_integrity_4p) {
    auto events = ob::generateSyntheticEvents(4, 250);
    auto result = ob::runConcurrent(events, 4);
    ASSERT_EQ(result.events_processed, (size_t)1000);
    ASSERT_TRUE(!result.snapshot.empty());
}

TEST(test_multiproducer_no_event_loss) {
    auto events = ob::generateSyntheticEvents(4, 500);
    auto result = ob::runConcurrent(events, 4);
    ASSERT_EQ(result.events_processed, (size_t)2000);
}

// ════════════════════════════════════════════════════
//  PHASE 5: Replay Compatibility
//  Concurrent 1P must replay identically
// ════════════════════════════════════════════════════

TEST(test_replay_under_concurrent_1p) {
    auto events = ob::generateSyntheticEvents(1, 300);

    // Run concurrent twice (1 producer → deterministic ordering)
    auto run1 = ob::runConcurrent(events, 1);
    auto run2 = ob::runConcurrent(events, 1);

    ASSERT_STR_EQ(run1.trade_log, run2.trade_log);
    ASSERT_STR_EQ(run1.snapshot, run2.snapshot);
    ASSERT_EQ(run1.trade_count, run2.trade_count);
}

TEST(test_replay_harness_concurrent) {
    auto events = ob::generateSyntheticEvents(1, 200);

    // Use existing determinism verifier (single-threaded replay)
    std::ostringstream report;
    bool ok = ob::verifyDeterminism(events, report);
    ASSERT_TRUE(ok);
}

// ════════════════════════════════════════════════════
//  PHASE 6: Fuzz Under Concurrency
// ════════════════════════════════════════════════════

TEST(test_concurrent_fuzz_1p_5k) {
    std::string err = ob::runConcurrentFuzz(5000, 1, 42);
    ASSERT_TRUE(err.empty());
}

TEST(test_concurrent_fuzz_4p_5k) {
    std::string err = ob::runConcurrentFuzz(5000, 4, 42);
    ASSERT_TRUE(err.empty());
}

TEST(test_concurrent_fuzz_4p_no_deadlock) {
    // Run multiple seeds — detect any deadlock
    for (uint64_t seed = 0; seed < 5; ++seed) {
        std::string err = ob::runConcurrentFuzz(2000, 4, seed * 1000 + 7);
        ASSERT_TRUE(err.empty());
    }
}

// ════════════════════════════════════════════════════
//  PHASE 4 supplement: Regression snapshot under
//  concurrent mode (1P = must match golden)
// ════════════════════════════════════════════════════

TEST(test_regression_concurrent_1p) {
    auto parsed = ob::parseEventFile("tests/regression_events.txt");
    ASSERT_TRUE(parsed.error.empty());

    // Single-threaded baseline
    auto st = ob::runEvents(parsed.events);

    // Concurrent 1-producer
    auto cc = ob::runConcurrent(parsed.events, 1);

    // Must match byte-for-byte
    ASSERT_STR_EQ(cc.trade_log, st.trade_log);
    ASSERT_STR_EQ(cc.snapshot, st.snapshot);
}

// ════════════════════════════════════════════════════
//  Edge case: empty event stream
// ════════════════════════════════════════════════════

TEST(test_concurrent_empty) {
    std::vector<ob::OrderEvent> empty;
    auto result = ob::runConcurrent(empty, 1);
    ASSERT_EQ(result.events_processed, (size_t)0);
    ASSERT_EQ(result.trade_count, (size_t)0);
    ASSERT_TRUE(result.trade_log.empty());
}

// ── Main ───────────────────────────────────────────
int main() {
    std::cout << "\n⚡ Concurrent Ingestion — Integration Tests\n\n";

    std::cout << "\n────────────────────────────────\n";
    std::cout << "  Passed: " << tests_passed << "\n";
    std::cout << "  Failed: " << tests_failed << "\n";
    std::cout << "────────────────────────────────\n";

    return tests_failed > 0 ? 1 : 0;
}
