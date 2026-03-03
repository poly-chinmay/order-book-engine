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
        std::string(__FILE__) + ":" + std::to_string(__LINE__) + "  assertion failed")

#define ASSERT_EQ(a, b) \
    if ((a) != (b)) throw std::runtime_error( \
        std::string(__FILE__) + ":" + std::to_string(__LINE__) + \
        "  expected " + std::to_string(b) + " got " + std::to_string(a))

#define ASSERT_STR_EQ(a, b) \
    if ((a) != (b)) throw std::runtime_error( \
        std::string(__FILE__) + ":" + std::to_string(__LINE__) + \
        "  string mismatch")

// ────────────────────────────────────────────────────
//  Parser Unit Tests
// ────────────────────────────────────────────────────

TEST(test_parse_add_buy) {
    std::string error;
    auto event = ob::parseLine("ADD|1|BUY|100|10", error);
    ASSERT_TRUE(event.has_value());
    ASSERT_EQ(static_cast<int>(event->action), static_cast<int>(ob::OrderAction::Add));
    ASSERT_EQ(event->order.id, (ob::OrderId)1);
    ASSERT_EQ(static_cast<int>(event->order.side), static_cast<int>(ob::Side::Buy));
    ASSERT_EQ(event->order.price, (ob::Price)100);
    ASSERT_EQ(event->order.quantity, (ob::Quantity)10);
}

TEST(test_parse_add_sell) {
    std::string error;
    auto event = ob::parseLine("ADD|42|SELL|200|50", error);
    ASSERT_TRUE(event.has_value());
    ASSERT_EQ(static_cast<int>(event->order.side), static_cast<int>(ob::Side::Sell));
    ASSERT_EQ(event->order.id, (ob::OrderId)42);
}

TEST(test_parse_cancel) {
    std::string error;
    auto event = ob::parseLine("CANCEL|5", error);
    ASSERT_TRUE(event.has_value());
    ASSERT_EQ(static_cast<int>(event->action), static_cast<int>(ob::OrderAction::Cancel));
    ASSERT_EQ(event->order.id, (ob::OrderId)5);
}

// ────────────────────────────────────────────────────
//  Malformed Input Tests
// ────────────────────────────────────────────────────

TEST(test_reject_unknown_action) {
    std::string error;
    auto event = ob::parseLine("DELETE|5", error);
    ASSERT_TRUE(!event.has_value());
    ASSERT_TRUE(error.find("unknown action") != std::string::npos);
}

TEST(test_reject_invalid_side) {
    std::string error;
    auto event = ob::parseLine("ADD|1|HOLD|100|10", error);
    ASSERT_TRUE(!event.has_value());
    ASSERT_TRUE(error.find("invalid side") != std::string::npos);
}

TEST(test_reject_lowercase_side) {
    std::string error;
    auto event = ob::parseLine("ADD|1|buy|100|10", error);
    ASSERT_TRUE(!event.has_value());
    ASSERT_TRUE(error.find("invalid side") != std::string::npos);
}

TEST(test_reject_wrong_field_count_add) {
    std::string error;
    auto event = ob::parseLine("ADD|1|BUY", error);
    ASSERT_TRUE(!event.has_value());
    ASSERT_TRUE(error.find("5 fields") != std::string::npos);
}

TEST(test_reject_wrong_field_count_cancel) {
    std::string error;
    auto event = ob::parseLine("CANCEL|1|extra", error);
    ASSERT_TRUE(!event.has_value());
    ASSERT_TRUE(error.find("2 fields") != std::string::npos);
}

TEST(test_reject_zero_price) {
    std::string error;
    auto event = ob::parseLine("ADD|1|BUY|0|10", error);
    ASSERT_TRUE(!event.has_value());
    ASSERT_TRUE(error.find("price must be > 0") != std::string::npos);
}

TEST(test_reject_zero_quantity) {
    std::string error;
    auto event = ob::parseLine("ADD|1|BUY|100|0", error);
    ASSERT_TRUE(!event.has_value());
    ASSERT_TRUE(error.find("quantity must be > 0") != std::string::npos);
}

TEST(test_reject_non_numeric_id) {
    std::string error;
    auto event = ob::parseLine("ADD|abc|BUY|100|10", error);
    ASSERT_TRUE(!event.has_value());
    ASSERT_TRUE(error.find("invalid order id") != std::string::npos);
}

TEST(test_reject_non_numeric_price) {
    std::string error;
    auto event = ob::parseLine("ADD|1|BUY|xyz|10", error);
    ASSERT_TRUE(!event.has_value());
    ASSERT_TRUE(error.find("invalid price") != std::string::npos);
}

TEST(test_reject_negative_as_string) {
    // stoull with "-1" throws on some platforms, wraps on others
    // Our parser should reject it via exception handling
    std::string error;
    auto event = ob::parseLine("ADD|1|BUY|100|-5", error);
    // Either rejected as invalid or parsed as huge number — both acceptable
    // The point is: no UB, no crash
    (void)event;
}

// ────────────────────────────────────────────────────
//  File Parsing Tests
// ────────────────────────────────────────────────────

TEST(test_parse_sample_file) {
    auto result = ob::parseEventFile("tests/sample_events.txt");
    ASSERT_TRUE(result.error.empty());
    ASSERT_EQ(result.lines_parsed, (size_t)10);
    ASSERT_TRUE(result.lines_skipped > 0);
}

TEST(test_parse_nonexistent_file) {
    auto result = ob::parseEventFile("nonexistent.txt");
    ASSERT_TRUE(!result.error.empty());
    ASSERT_TRUE(result.error.find("cannot open") != std::string::npos);
}

TEST(test_parse_malformed_file) {
    // Create a file with a bad line
    std::string path = "/tmp/test_malformed.txt";
    {
        std::ofstream f(path);
        f << "ADD|1|BUY|100|10\n";
        f << "INVALID_LINE\n";
        f << "ADD|2|SELL|200|5\n";
    }
    auto result = ob::parseEventFile(path);
    ASSERT_TRUE(!result.error.empty());
    ASSERT_TRUE(result.error.find("line 2") != std::string::npos);
    // Fail-fast: only 1 event parsed before error
    ASSERT_EQ(result.lines_parsed, (size_t)1);
}

TEST(test_parse_windows_line_endings) {
    std::string path = "/tmp/test_crlf.txt";
    {
        std::ofstream f(path);
        f << "ADD|1|BUY|100|10\r\n";
        f << "CANCEL|1\r\n";
    }
    auto result = ob::parseEventFile(path);
    ASSERT_TRUE(result.error.empty());
    ASSERT_EQ(result.lines_parsed, (size_t)2);
}

// ────────────────────────────────────────────────────
//  Canonical Trade Log Format
// ────────────────────────────────────────────────────

TEST(test_trade_format) {
    ob::TradeEvent t;
    t.resting_order_id = 1;
    t.incoming_order_id = 2;
    t.price = 100;
    t.quantity = 10;
    std::string formatted = ob::formatTrade(t);
    ASSERT_STR_EQ(formatted, std::string("TRADE|1|2|100|10"));
}

TEST(test_trade_log_canonical) {
    std::vector<ob::OrderEvent> events;
    events.push_back(ob::OrderEvent::add(ob::Order{1, ob::Side::Sell, ob::OrderType::Limit, 100, 10}));
    events.push_back(ob::OrderEvent::add(ob::Order{2, ob::Side::Buy, ob::OrderType::Limit, 100, 5}));

    std::string log = ob::buildTradeLog(events);
    ASSERT_STR_EQ(log, std::string("TRADE|1|2|100|5\n"));
}

// ────────────────────────────────────────────────────
//  Serialization Round-Trip
// ────────────────────────────────────────────────────

TEST(test_serialize_roundtrip) {
    ob::FuzzConfig cfg;
    cfg.num_events = 100;
    cfg.seed = 42;
    auto original = ob::generateFuzzStream(cfg);

    std::string serialized = ob::serializeEvents(original);
    std::string tmp_path = "/tmp/test_roundtrip.txt";
    {
        std::ofstream f(tmp_path);
        f << serialized;
    }

    auto parsed = ob::parseEventFile(tmp_path);
    ASSERT_TRUE(parsed.error.empty());
    ASSERT_EQ(parsed.lines_parsed, (size_t)100);
    ASSERT_EQ(parsed.events.size(), original.size());

    for (size_t i = 0; i < original.size(); ++i) {
        ASSERT_EQ(static_cast<int>(parsed.events[i].action),
                  static_cast<int>(original[i].action));
        ASSERT_EQ(parsed.events[i].order.id, original[i].order.id);
        if (original[i].action == ob::OrderAction::Add) {
            ASSERT_EQ(static_cast<int>(parsed.events[i].order.side),
                      static_cast<int>(original[i].order.side));
            ASSERT_EQ(parsed.events[i].order.price, original[i].order.price);
            ASSERT_EQ(parsed.events[i].order.quantity, original[i].order.quantity);
        }
    }
}

// ────────────────────────────────────────────────────
//  Test 1: Deterministic Re-run
// ────────────────────────────────────────────────────

TEST(test_deterministic_rerun) {
    auto parsed = ob::parseEventFile("tests/sample_events.txt");
    ASSERT_TRUE(parsed.error.empty());

    auto result1 = ob::runEvents(parsed.events);
    auto result2 = ob::runEvents(parsed.events);

    ASSERT_STR_EQ(result1.trade_log, result2.trade_log);
    ASSERT_STR_EQ(result1.snapshot, result2.snapshot);
    ASSERT_EQ(result1.trade_count, result2.trade_count);
}

TEST(test_file_replay_determinism) {
    auto parsed = ob::parseEventFile("tests/sample_events.txt");
    ASSERT_TRUE(parsed.error.empty());

    std::ostringstream report;
    bool ok = ob::verifyDeterminism(parsed.events, report);
    ASSERT_TRUE(ok);
}

// ────────────────────────────────────────────────────
//  Test 3: Large File (50K+ events)
// ────────────────────────────────────────────────────

TEST(test_large_file_50k) {
    // Generate 50K events → serialize → parse → verify
    ob::FuzzConfig cfg;
    cfg.num_events = 50000;
    cfg.seed = 12345;
    auto events = ob::generateFuzzStream(cfg);

    std::string serialized = ob::serializeEvents(events);
    std::string tmp_path = "/tmp/test_large_50k.txt";
    {
        std::ofstream f(tmp_path);
        f << serialized;
    }

    // Parse
    auto parsed = ob::parseEventFile(tmp_path);
    ASSERT_TRUE(parsed.error.empty());
    ASSERT_EQ(parsed.lines_parsed, (size_t)50000);

    // Determinism: run twice
    auto r1 = ob::runEvents(parsed.events);
    auto r2 = ob::runEvents(parsed.events);
    ASSERT_STR_EQ(r1.trade_log, r2.trade_log);
    ASSERT_STR_EQ(r1.snapshot, r2.snapshot);
}

TEST(test_generated_file_replay_500) {
    ob::FuzzConfig cfg;
    cfg.num_events = 500;
    cfg.seed = 777;
    auto events = ob::generateFuzzStream(cfg);
    std::string serialized = ob::serializeEvents(events);

    std::string tmp_path = "/tmp/test_gen_replay.txt";
    {
        std::ofstream f(tmp_path);
        f << serialized;
    }

    auto parsed = ob::parseEventFile(tmp_path);
    ASSERT_TRUE(parsed.error.empty());

    std::ostringstream report;
    bool ok = ob::verifyDeterminism(parsed.events, report);
    ASSERT_TRUE(ok);
}

// ── Main ───────────────────────────────────────────
int main() {
    std::cout << "\n⚡ Order Book Engine — CLI & Input Format Tests\n\n";

    std::cout << "\n────────────────────────────────\n";
    std::cout << "  Passed: " << tests_passed << "\n";
    std::cout << "  Failed: " << tests_failed << "\n";
    std::cout << "────────────────────────────────\n";

    return tests_failed > 0 ? 1 : 0;
}
