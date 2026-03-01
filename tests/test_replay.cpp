#include "replay.hpp"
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

// ────────────────────────────────────────────────────
//  Experiment 1 — Deterministic Stability
// ────────────────────────────────────────────────────

TEST(experiment1_simple_determinism) {
    // Simple stream: 3 resting asks + 1 aggressive buy
    std::vector<ob::OrderEvent> events;
    events.push_back(ob::OrderEvent::add({ 1, ob::Side::Sell, ob::OrderType::Limit, 100, 10 }));
    events.push_back(ob::OrderEvent::add({ 2, ob::Side::Sell, ob::OrderType::Limit, 100,  5 }));
    events.push_back(ob::OrderEvent::add({ 3, ob::Side::Sell, ob::OrderType::Limit, 101,  7 }));
    events.push_back(ob::OrderEvent::add({ 4, ob::Side::Buy,  ob::OrderType::Limit, 101, 20 }));

    std::ostringstream report;
    bool deterministic = ob::verifyDeterminism(events, report);
    ASSERT_TRUE(deterministic);
}

TEST(experiment1_stability_100_runs) {
    // Run same stream 100 times, all must match first run
    std::vector<ob::OrderEvent> events;
    events.push_back(ob::OrderEvent::add({ 1, ob::Side::Sell, ob::OrderType::Limit, 100, 10 }));
    events.push_back(ob::OrderEvent::add({ 2, ob::Side::Buy,  ob::OrderType::Limit, 100,  5 }));
    events.push_back(ob::OrderEvent::add({ 3, ob::Side::Sell, ob::OrderType::Limit,  99, 20 }));
    events.push_back(ob::OrderEvent::add({ 4, ob::Side::Buy,  ob::OrderType::Limit, 100, 30 }));
    events.push_back(ob::OrderEvent::cancel(1));
    events.push_back(ob::OrderEvent::add({ 5, ob::Side::Buy,  ob::OrderType::Limit, 101, 10 }));

    auto baseline = ob::runReplay(events);

    for (int i = 0; i < 100; ++i) {
        auto run_i = ob::runReplay(events);
        std::ostringstream report;
        bool match = ob::compareReplays(baseline, run_i, report);
        if (!match) {
            throw std::runtime_error("Drift at run " + std::to_string(i) +
                                     ": " + report.str());
        }
    }
}

// ────────────────────────────────────────────────────
//  Experiment 2 — Drift Detection Validation
// ────────────────────────────────────────────────────

TEST(experiment2_detects_trade_log_drift) {
    // Verify comparator correctly detects mismatched trade logs
    ob::ReplayResult a, b;
    a.trade_log = { "T|1|4|100|10", "T|2|4|100|5" };
    a.book_snapshot = "S|0|0|0\n";

    b.trade_log = { "T|1|4|100|10", "T|2|4|100|7" };  // qty differs
    b.book_snapshot = "S|0|0|0\n";

    std::ostringstream report;
    bool match = ob::compareReplays(a, b, report);
    ASSERT_FALSE(match);

    // Report must mention index 1
    std::string rpt = report.str();
    ASSERT_TRUE(rpt.find("index 1") != std::string::npos);
}

TEST(experiment2_detects_snapshot_drift) {
    // Verify comparator detects mismatched snapshots
    ob::ReplayResult a, b;
    a.trade_log = {};
    a.book_snapshot = "A|100|1|10|1\nS|1|0|1\n";

    b.trade_log = {};
    b.book_snapshot = "A|100|1|10|2\nS|1|0|1\n";  // sequence differs

    std::ostringstream report;
    bool match = ob::compareReplays(a, b, report);
    ASSERT_FALSE(match);
    ASSERT_TRUE(report.str().find("snapshot mismatch") != std::string::npos);
}

TEST(experiment2_detects_trade_count_drift) {
    // Different number of trades
    ob::ReplayResult a, b;
    a.trade_log = { "T|1|2|100|10" };
    a.book_snapshot = "S|0|0|0\n";

    b.trade_log = { "T|1|2|100|10", "T|3|2|101|5" };
    b.book_snapshot = "S|0|0|0\n";

    std::ostringstream report;
    bool match = ob::compareReplays(a, b, report);
    ASSERT_FALSE(match);
    ASSERT_TRUE(report.str().find("size mismatch") != std::string::npos);
}

// ────────────────────────────────────────────────────
//  Experiment 3 — Complex Edge Case Replay
// ────────────────────────────────────────────────────

TEST(experiment3_complex_edge_stream) {
    // Complex stream covering:
    //   - Multi-level partial fills
    //   - Interleaved cancellations
    //   - Same-price FIFO stacking
    //   - Book fully clearing and rebuilding
    std::vector<ob::OrderEvent> events;

    // Phase 1: Build up ask side
    events.push_back(ob::OrderEvent::add({ 1, ob::Side::Sell, ob::OrderType::Limit, 100, 10 }));
    events.push_back(ob::OrderEvent::add({ 2, ob::Side::Sell, ob::OrderType::Limit, 100,  5 }));
    events.push_back(ob::OrderEvent::add({ 3, ob::Side::Sell, ob::OrderType::Limit, 100,  8 }));
    events.push_back(ob::OrderEvent::add({ 4, ob::Side::Sell, ob::OrderType::Limit, 101, 20 }));
    events.push_back(ob::OrderEvent::add({ 5, ob::Side::Sell, ob::OrderType::Limit, 102, 15 }));

    // Phase 2: Interleaved cancel
    events.push_back(ob::OrderEvent::cancel(2));  // cancel middle of FIFO at 100

    // Phase 3: Build up bid side
    events.push_back(ob::OrderEvent::add({ 6, ob::Side::Buy, ob::OrderType::Limit, 98, 50 }));
    events.push_back(ob::OrderEvent::add({ 7, ob::Side::Buy, ob::OrderType::Limit, 97, 30 }));

    // Phase 4: Aggressive buy — multi-level sweep through asks
    events.push_back(ob::OrderEvent::add({ 8, ob::Side::Buy, ob::OrderType::Limit, 101, 25 }));
    // Should fill: ask1(10@100) + ask3(8@100) + ask4(7of20@101) = 25

    // Phase 5: Cancel a partially-filled ask
    events.push_back(ob::OrderEvent::cancel(4));  // cancel remaining 13 of ask4

    // Phase 6: Another aggressive buy to clear remaining
    events.push_back(ob::OrderEvent::add({ 9, ob::Side::Buy, ob::OrderType::Limit, 102, 15 }));
    // Should fill: ask5(15@102)

    // Phase 7: Book should have only bid orders now — rebuild ask side
    events.push_back(ob::OrderEvent::add({ 10, ob::Side::Sell, ob::OrderType::Limit, 99, 40 }));
    // Should match: bid6(40of50@98)? No — sell@99 > bid@98, no match.
    // This rests as ask.

    // Phase 8: Aggressive sell to sweep bids
    events.push_back(ob::OrderEvent::add({ 11, ob::Side::Sell, ob::OrderType::Limit, 96, 100 }));
    // Should fill: bid6(50@98) + bid7(30@97) = 80, rest 20@96

    // Phase 9: Final cancel to leave clean state
    events.push_back(ob::OrderEvent::cancel(10));

    // Verify determinism
    std::ostringstream report;
    bool deterministic = ob::verifyDeterminism(events, report);
    ASSERT_TRUE(deterministic);

    // Also verify the replay produces expected results
    auto result = ob::runReplay(events);

    // Count expected trades:
    // Phase 4: 3 trades (ask1, ask3, partial ask4)
    // Phase 6: 1 trade (ask5)
    // Phase 8: 2 trades (bid6, bid7)
    // Total: 6 trades
    ASSERT_EQ(result.trade_log.size(), (size_t)6);

    // Verify trade serialization format
    for (const auto& line : result.trade_log) {
        ASSERT_TRUE(line.substr(0, 2) == "T|");
    }

    // Verify snapshot contains the remaining sell@96 (20 qty) + ask@99 was cancelled
    // Actually: sell order 11 had 100 qty, filled 80, rests 20@96 on ask side
    // Order 10 was cancelled
    // Final: 1 ask (order 11 @ 96, qty 20)
    std::string snap = result.book_snapshot;
    ASSERT_TRUE(snap.find("A|96|11|20|") != std::string::npos);
    ASSERT_TRUE(snap.find("S|1|0|1") != std::string::npos);
}

TEST(experiment3_book_clear_and_rebuild) {
    // Book fully empties, then rebuilds — replay must be stable
    std::vector<ob::OrderEvent> events;

    // Fill both sides
    events.push_back(ob::OrderEvent::add({ 1, ob::Side::Buy,  ob::OrderType::Limit, 100, 10 }));
    events.push_back(ob::OrderEvent::add({ 2, ob::Side::Sell, ob::OrderType::Limit, 100, 10 }));
    // Book is now empty (full match)

    // Rebuild
    events.push_back(ob::OrderEvent::add({ 3, ob::Side::Buy,  ob::OrderType::Limit, 95, 100 }));
    events.push_back(ob::OrderEvent::add({ 4, ob::Side::Sell, ob::OrderType::Limit, 105, 100 }));

    std::ostringstream report;
    bool ok = ob::verifyDeterminism(events, report);
    ASSERT_TRUE(ok);

    // Verify final snapshot has both sides
    auto result = ob::runReplay(events);
    ASSERT_TRUE(result.book_snapshot.find("B|95|3|100|") != std::string::npos);
    ASSERT_TRUE(result.book_snapshot.find("A|105|4|100|") != std::string::npos);
}

TEST(experiment3_empty_stream) {
    // Empty event stream — should still be deterministic
    std::vector<ob::OrderEvent> events;
    std::ostringstream report;
    bool ok = ob::verifyDeterminism(events, report);
    ASSERT_TRUE(ok);
}

TEST(experiment3_snapshot_format_verification) {
    // Verify snapshot format is exactly as specified
    std::vector<ob::OrderEvent> events;
    events.push_back(ob::OrderEvent::add({ 1, ob::Side::Sell, ob::OrderType::Limit, 200, 50 }));
    events.push_back(ob::OrderEvent::add({ 2, ob::Side::Buy,  ob::OrderType::Limit, 100, 30 }));

    auto result = ob::runReplay(events);

    // Split snapshot into lines
    std::istringstream ss(result.book_snapshot);
    std::string line;
    std::vector<std::string> lines;
    while (std::getline(ss, line)) lines.push_back(line);

    // Should be: 1 ask line, 1 bid line, 1 summary line = 3 lines
    ASSERT_EQ(lines.size(), (size_t)3);
    ASSERT_TRUE(lines[0].substr(0, 2) == "A|");  // ask first
    ASSERT_TRUE(lines[1].substr(0, 2) == "B|");  // then bid
    ASSERT_TRUE(lines[2].substr(0, 2) == "S|");  // then summary
}

// ── Main ───────────────────────────────────────────
int main() {
    std::cout << "\n⚡ Order Book Engine — Replay & Drift Detection Tests\n\n";

    std::cout << "\n────────────────────────────────\n";
    std::cout << "  Passed: " << tests_passed << "\n";
    std::cout << "  Failed: " << tests_failed << "\n";
    std::cout << "────────────────────────────────\n";

    return tests_failed > 0 ? 1 : 0;
}
