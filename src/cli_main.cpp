#include "cli.hpp"
#include "fuzz.hpp"
#include "replay.hpp"
#include <iostream>
#include <fstream>
#include <string>

static void printUsage(const char* prog) {
    std::cout << "Usage: " << prog << " <command> [options]\n\n"
              << "Commands:\n"
              << "  run <file>       Process events from file, print trades + snapshot\n"
              << "  replay <file>    Run file twice, verify deterministic replay\n"
              << "  generate <N>     Generate N random events to stdout\n"
              << "\nFile format (pipe-delimited, one event per line):\n"
              << "  ADD|{id}|BUY|{price}|{qty}\n"
              << "  ADD|{id}|SELL|{price}|{qty}\n"
              << "  CANCEL|{id}\n"
              << "  # comment lines start with #\n";
}

int main(int argc, char* argv[]) {
    if (argc < 2) {
        printUsage(argv[0]);
        return 1;
    }

    std::string cmd = argv[1];

    // ── RUN: process file ──────────────────────────
    if (cmd == "run" && argc >= 3) {
        ob::processFile(argv[2], std::cout);
        return 0;
    }

    // ── REPLAY: verify deterministic replay ────────
    if (cmd == "replay" && argc >= 3) {
        auto parsed = ob::parseEventFile(argv[2]);
        if (!parsed.error.empty()) {
            std::cerr << "ERROR: " << parsed.error << "\n";
            return 1;
        }

        std::cout << "Parsed " << parsed.lines_parsed << " events\n";
        std::cout << "Running replay verification...\n\n";

        std::ostringstream report;
        bool ok = ob::verifyDeterminism(parsed.events, report);
        std::cout << report.str();

        return ok ? 0 : 1;
    }

    // ── GENERATE: write random events to stdout ────
    if (cmd == "generate" && argc >= 3) {
        size_t n = std::stoull(argv[2]);
        ob::FuzzConfig cfg;
        cfg.num_events = n;
        cfg.seed = 42;

        auto events = ob::generateFuzzStream(cfg);
        std::cout << ob::serializeEvents(events);
        return 0;
    }

    printUsage(argv[0]);
    return 1;
}
