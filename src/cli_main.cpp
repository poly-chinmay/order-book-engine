#include "cli.hpp"
#include "fuzz.hpp"
#include "replay.hpp"
#include "latency.hpp"
#include <iostream>
#include <fstream>
#include <string>
#include <sstream>
#include <cstring>

// ── CLI: Deterministic Order Book Engine ───────────
//
//   Mode A: ./engine --input events.txt
//           Process events, output canonical trade log + snapshot
//
//   Mode B: ./engine --input events.txt --latency
//           + per-event latency measurement + percentile summary
//
//   Mode C: ./engine --input events.txt --replay-verify
//           Run twice, compare trade logs, print PASS/FAIL
//
//   Generate: ./engine --generate N [--seed S]
//           Write N random events to stdout
//
// The CLI layer is pure I/O orchestration.
// Engine core (order_book.hpp/cpp) never touches files or stdout.

static void printUsage(const char* prog) {
    std::cerr
        << "Usage:\n"
        << "  " << prog << " --input <file>                 Process events, output trades\n"
        << "  " << prog << " --input <file> --latency       + latency measurement\n"
        << "  " << prog << " --input <file> --replay-verify Run twice, verify determinism\n"
        << "  " << prog << " --generate <N> [--seed <S>]    Generate N random events\n"
        << "\n"
        << "Event file format (pipe-delimited, one per line):\n"
        << "  ADD|{id}|BUY|{price}|{qty}\n"
        << "  ADD|{id}|SELL|{price}|{qty}\n"
        << "  CANCEL|{id}\n"
        << "  # comment (ignored)\n"
        << "\n"
        << "Trade log output format:\n"
        << "  TRADE|{resting_id}|{incoming_id}|{price}|{qty}\n";
}

// ── Parse command-line arguments ───────────────────
struct CLIArgs {
    std::string input_file;
    bool        latency_mode  = false;
    bool        replay_verify = false;
    bool        generate_mode = false;
    size_t      generate_n    = 0;
    uint64_t    seed          = 42;
    bool        valid         = false;
};

static CLIArgs parseArgs(int argc, char* argv[]) {
    CLIArgs args;

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];

        if (arg == "--input" && i + 1 < argc) {
            args.input_file = argv[++i];
        } else if (arg == "--latency") {
            args.latency_mode = true;
        } else if (arg == "--replay-verify") {
            args.replay_verify = true;
        } else if (arg == "--generate" && i + 1 < argc) {
            args.generate_mode = true;
            args.generate_n = std::stoull(argv[++i]);
        } else if (arg == "--seed" && i + 1 < argc) {
            args.seed = std::stoull(argv[++i]);
        } else {
            return args;  // invalid
        }
    }

    // Validate: must have --input or --generate
    if (!args.input_file.empty() || args.generate_mode) {
        args.valid = true;
    }
    // Can't combine --latency and --replay-verify
    if (args.latency_mode && args.replay_verify) {
        args.valid = false;
    }

    return args;
}

// ── Mode A: Normal execution ───────────────────────
// Parse → process → output canonical trade log + snapshot
static int modeNormal(const std::vector<ob::OrderEvent>& events, size_t parsed, size_t skipped) {
    std::cout << "Parsed " << parsed << " events ("
              << skipped << " comments/blank)\n\n";

    auto result = ob::runEvents(events);

    // Output canonical trade log
    std::cout << result.trade_log;

    std::cout << "\n" << result.trade_count << " trade(s) executed\n";
    std::cout << "Final: " << result.bid_levels << " bid levels, "
              << result.ask_levels << " ask levels, "
              << result.total_orders << " orders\n";
    std::cout << "\n── Snapshot ──\n" << result.snapshot;

    return 0;
}

// ── Mode B: Latency measurement ────────────────────
// Process with per-event timing, report percentiles
static int modeLatency(const std::vector<ob::OrderEvent>& events, size_t parsed, size_t skipped) {
    std::cout << "Parsed " << parsed << " events ("
              << skipped << " comments/blank)\n\n";

    ob::OrderBook book;
    ob::LatencyHistogram add_hist(events.size());
    ob::LatencyHistogram cancel_hist(events.size());
    ob::LatencyHistogram all_hist(events.size());
    std::ostringstream trade_log;

    book.onTrade([&](const ob::TradeEvent& t) {
        trade_log << ob::formatTrade(t) << "\n";
    });

    for (const auto& event : events) {
        auto start = ob::Timer::now();
        book.processEvent(event);
        auto end = ob::Timer::now();

        uint64_t ns = ob::Timer::nanosBetween(start, end);
        all_hist.record(ns);

        if (event.action == ob::OrderAction::Add) {
            add_hist.record(ns);
        } else {
            cancel_hist.record(ns);
        }
    }

    // Trade log (canonical)
    std::cout << trade_log.str();
    std::cout << "\n── Latency Results ──\n";

    ob::LatencyHistogram::printStats("All Events", all_hist.compute());
    ob::LatencyHistogram::printStats("Add Orders", add_hist.compute());
    ob::LatencyHistogram::printStats("Cancel Orders", cancel_hist.compute());

    // Invariant check
    std::string violation = ob::checkInvariants(book);
    if (!violation.empty()) {
        std::cerr << "\n✗ INVARIANT VIOLATION: " << violation << "\n";
        return 1;
    }
    std::cout << "\n✓ All invariants hold\n";

    return 0;
}

// ── Mode C: Replay verification ────────────────────
// Run twice, compare trade logs byte-by-byte
static int modeReplayVerify(const std::vector<ob::OrderEvent>& events, size_t parsed) {
    std::cout << "Parsed " << parsed << " events\n";
    std::cout << "Running replay verification...\n\n";

    // Run 1
    auto result1 = ob::runEvents(events);
    // Run 2
    auto result2 = ob::runEvents(events);

    bool trade_match    = (result1.trade_log == result2.trade_log);
    bool snapshot_match = (result1.snapshot == result2.snapshot);

    if (trade_match && snapshot_match) {
        std::cout << "PASS: Trade log (" << result1.trade_count
                  << " trades) and snapshot are byte-identical.\n";
        return 0;
    } else {
        std::cout << "FAIL: Replay divergence detected.\n";
        if (!trade_match)    std::cout << "  ✗ Trade log differs\n";
        if (!snapshot_match) std::cout << "  ✗ Snapshot differs\n";
        return 1;
    }
}

int main(int argc, char* argv[]) {
    if (argc < 2) {
        printUsage(argv[0]);
        return 1;
    }

    auto args = parseArgs(argc, argv);
    if (!args.valid) {
        printUsage(argv[0]);
        return 1;
    }

    // ── Generate mode ──────────────────────────────
    if (args.generate_mode) {
        ob::FuzzConfig cfg;
        cfg.num_events = args.generate_n;
        cfg.seed = args.seed;
        auto events = ob::generateFuzzStream(cfg);
        std::cout << ob::serializeEvents(events);
        return 0;
    }

    // ── Parse input file ───────────────────────────
    auto parsed = ob::parseEventFile(args.input_file);
    if (!parsed.error.empty()) {
        std::cerr << "ERROR: " << parsed.error << "\n";
        return 1;
    }

    // ── Dispatch to mode ───────────────────────────
    if (args.replay_verify) {
        return modeReplayVerify(parsed.events, parsed.lines_parsed);
    } else if (args.latency_mode) {
        return modeLatency(parsed.events, parsed.lines_parsed, parsed.lines_skipped);
    } else {
        return modeNormal(parsed.events, parsed.lines_parsed, parsed.lines_skipped);
    }
}
