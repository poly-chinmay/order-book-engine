#include "order_book.hpp"
#include "fuzz.hpp"
#include "latency.hpp"
#include "replay.hpp"
#include <iostream>
#include <sstream>

// ── Latency Benchmark ──────────────────────────────
//
// METHODOLOGY (read before interpreting results):
//
//   1. Stream generation:
//      - Warmup stream: 10K events, seed 42 (fills pool, warms caches)
//      - Measurement stream: 100K events, seed 43 (different to prevent
//        branch predictor from learning warmup pattern)
//
//   2. Warmup phase (NOT measured):
//      Process 10K events to warm:
//      - L1/L2 cache (OrderBook working set)
//      - Branch predictor (matching loop)
//      - Pool free-list (allocate + recycle slots)
//      - TLB (pool, map, hash-table pages)
//
//   3. Measurement phase:
//      For each event:
//        start = steady_clock::now()
//        book.processEvent(event)     ← ONLY this is timed
//        end = steady_clock::now()
//        histogram.record(end - start)
//
//      NO I/O, logging, allocation, or invariant checking
//      inside the measured region.
//
//   4. Per-sample overhead:
//      ~50ns (two steady_clock::now() calls).
//      NOT subtracted from results.
//      Relative comparisons (add vs cancel, P50 vs P99) remain accurate.
//
//   5. Percentile computation:
//      Full sort of sample vector, nearest-rank method.
//      Exact integer nanoseconds — no approximation.
//
//   6. Post-measurement:
//      - Invariant check (7 properties)
//      - Replay verification (determinism)
//
// ENVIRONMENTAL REQUIREMENTS:
//   - Build: Release (-O3 -march=native -DNDEBUG)
//   - Power: plugged in (not battery)
//   - Background: minimal other processes
//   - Results vary with CPU, load, thermal state

int main() {
    std::cout << "═══════════════════════════════════════════\n";
    std::cout << "  Order Book Engine — Latency Benchmark\n";
    std::cout << "═══════════════════════════════════════════\n";

    // ── Configuration ──────────────────────────────
    constexpr size_t WARMUP_EVENTS = 10000;
    constexpr size_t BENCH_EVENTS  = 100000;
    constexpr uint64_t WARMUP_SEED = 42;
    constexpr uint64_t BENCH_SEED  = 43;  // different from warmup

    // ── Generate deterministic streams ─────────────
    // Streams generated BEFORE measurement — no generator
    // overhead contaminates timing.
    ob::FuzzConfig warmup_cfg;
    warmup_cfg.num_events = WARMUP_EVENTS;
    warmup_cfg.seed = WARMUP_SEED;

    ob::FuzzConfig bench_cfg;
    bench_cfg.num_events = BENCH_EVENTS;
    bench_cfg.seed = BENCH_SEED;

    auto warmup_events = ob::generateFuzzStream(warmup_cfg);
    auto bench_events  = ob::generateFuzzStream(bench_cfg);

    // ── Pre-allocate histograms ────────────────────
    // reserve() guarantees NO realloc during recording.
    ob::LatencyHistogram add_hist(BENCH_EVENTS);
    ob::LatencyHistogram cancel_hist(BENCH_EVENTS);
    ob::LatencyHistogram all_hist(BENCH_EVENTS);

    // ── Create book ────────────────────────────────
    ob::OrderBook book;
    // NO trade callback — isolate matching from callback overhead

    // ── Phase 1: Warmup (NOT measured) ─────────────
    std::cout << "\nPhase 1: Warmup (" << WARMUP_EVENTS << " events)... ";
    for (const auto& event : warmup_events) {
        book.processEvent(event);
    }
    std::cout << "done\n";
    std::cout << "  Book: " << book.totalOrderCount() << " resting orders, "
              << book.bidLevelCount() << " bid levels, "
              << book.askLevelCount() << " ask levels\n";

    // ── Phase 2: Measurement ───────────────────────
    // CRITICAL: No I/O, no logging, no allocation, no invariant
    // checking inside this loop. Only: timer + processEvent + record.
    std::cout << "Phase 2: Measurement (" << BENCH_EVENTS << " events)... ";

    for (const auto& event : bench_events) {
        // ── start_timer ────────────────────────────
        auto start = ob::Timer::now();

        // ── process_event ──────────────────────────
        book.processEvent(event);

        // ── stop_timer ─────────────────────────────
        auto end = ob::Timer::now();

        // ── record_latency ─────────────────────────
        uint64_t ns = ob::Timer::nanosBetween(start, end);
        all_hist.record(ns);

        if (event.action == ob::OrderAction::Add) {
            add_hist.record(ns);
        } else {
            cancel_hist.record(ns);
        }
    }
    std::cout << "done\n";

    // ── Phase 3: Compute & Report ──────────────────
    // Sort + percentile computation happens here (NOT in hot path)
    auto all_stats    = all_hist.compute();
    auto add_stats    = add_hist.compute();
    auto cancel_stats = cancel_hist.compute();

    ob::LatencyHistogram::printStats("All Events (processEvent)", all_stats);
    ob::LatencyHistogram::printStats("Add Orders (matching + insert)", add_stats);
    ob::LatencyHistogram::printStats("Cancel Orders (lookup + unlink)", cancel_stats);

    std::cout << "\nFinal book: "
              << book.bidLevelCount() << " bid levels, "
              << book.askLevelCount() << " ask levels, "
              << book.totalOrderCount() << " total orders\n";

    // ── Phase 4: Post-measurement validation ───────
    // Verify instrumentation did NOT break engine behavior.
    std::cout << "\n── Post-Measurement Validation ────────\n";

    // 4a. Invariant check
    std::string violation = ob::checkInvariants(book);
    if (violation.empty()) {
        std::cout << "  ✓ All 7 invariants hold\n";
    } else {
        std::cout << "  ✗ INVARIANT VIOLATION: " << violation << "\n";
        return 1;
    }

    // 4b. Replay determinism (re-run same bench stream)
    std::ostringstream replay_report;
    bool replay_ok = ob::verifyDeterminism(bench_events, replay_report);
    if (replay_ok) {
        std::cout << "  ✓ Replay stable (byte-identical)\n";
    } else {
        std::cout << "  ✗ REPLAY DRIFT: " << replay_report.str() << "\n";
        return 1;
    }

    // ── Methodology Documentation ──────────────────
    std::cout << "\n── Methodology ────────────────────────\n";
    std::cout << "  Timer:       std::chrono::steady_clock\n";
    std::cout << "  Precision:   ~1ns (platform native)\n";
    std::cout << "  Overhead:    ~50ns per sample (2x now())\n";
    std::cout << "  Warmup:      " << WARMUP_EVENTS
              << " events (seed " << WARMUP_SEED << ")\n";
    std::cout << "  Measured:    " << BENCH_EVENTS
              << " events (seed " << BENCH_SEED << ")\n";
    std::cout << "  Build:       Release (-O3 -march=native -DNDEBUG)\n";
    std::cout << "  Percentile:  nearest-rank on full sort\n";
    std::cout << "  Subtracted:  nothing (raw wall-clock)\n";
    std::cout << "  Callback:    none (isolated matching)\n";

    std::cout << "\n── Interpretation Notes ───────────────\n";
    std::cout << "  • Absolute values include ~50ns timer overhead\n";
    std::cout << "  • P99/P50 ratio is valid (overhead cancels)\n";
    std::cout << "  • Max reflects OS scheduling jitter, not engine\n";
    std::cout << "  • Results vary with CPU, load, thermal state\n";
    std::cout << "  • Run plugged in, minimal background processes\n";

    return 0;
}
