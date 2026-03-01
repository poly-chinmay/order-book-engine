#include "order_book.hpp"
#include "fuzz.hpp"
#include "latency.hpp"
#include <iostream>
#include <chrono>

// ── Benchmark: Latency Measurement ─────────────────
//
// Methodology:
//   1. Generate a deterministic event stream (fuzz generator, fixed seed).
//   2. Warmup: process 10K events (not measured) to fill pool free-list.
//   3. Measurement: process N events, timing each individually.
//   4. Timing uses steady_clock OUTSIDE the hot loop call.
//   5. Percentiles computed after all measurements via sort.
//   6. No allocation/IO during measurement phase.
//
// What we measure:
//   - addOrder latency (includes matching if crossing)
//   - cancelOrder latency
//   - Combined processEvent latency
//
// What we DON'T measure (to avoid illusions):
//   - We don't time individual match iterations
//   - We don't subtract measurement overhead
//   - We don't cherry-pick warm samples

int main() {
    std::cout << "═══════════════════════════════════════\n";
    std::cout << "  Order Book Engine — Latency Benchmark\n";
    std::cout << "═══════════════════════════════════════\n";

    // ── Configuration ──────────────────────────────
    constexpr size_t WARMUP_EVENTS = 10000;
    constexpr size_t BENCH_EVENTS  = 100000;
    constexpr uint64_t SEED        = 42;

    // ── Generate deterministic streams ─────────────
    ob::FuzzConfig warmup_cfg;
    warmup_cfg.num_events = WARMUP_EVENTS;
    warmup_cfg.seed = SEED;

    ob::FuzzConfig bench_cfg;
    bench_cfg.num_events = BENCH_EVENTS;
    bench_cfg.seed = SEED + 1;  // different seed for measurement

    auto warmup_events = ob::generateFuzzStream(warmup_cfg);
    auto bench_events  = ob::generateFuzzStream(bench_cfg);

    // ── Histograms ─────────────────────────────────
    ob::LatencyHistogram add_hist(BENCH_EVENTS);
    ob::LatencyHistogram cancel_hist(BENCH_EVENTS);
    ob::LatencyHistogram all_hist(BENCH_EVENTS);

    // ── Create book + warmup ───────────────────────
    ob::OrderBook book;

    std::cout << "\nWarmup: " << WARMUP_EVENTS << " events... ";
    for (const auto& event : warmup_events) {
        book.processEvent(event);
    }
    std::cout << "done (" << book.totalOrderCount() << " resting orders)\n";

    // ── Measurement phase ──────────────────────────
    std::cout << "Benchmark: " << BENCH_EVENTS << " events... ";

    for (const auto& event : bench_events) {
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
    std::cout << "done\n";

    // ── Results ────────────────────────────────────
    auto all_stats    = all_hist.compute();
    auto add_stats    = add_hist.compute();
    auto cancel_stats = cancel_hist.compute();

    ob::LatencyHistogram::printStats("All Events (processEvent)", all_stats);
    ob::LatencyHistogram::printStats("Add Orders (addOrder)", add_stats);
    ob::LatencyHistogram::printStats("Cancel Orders (cancelOrder)", cancel_stats);

    std::cout << "\nFinal book state: "
              << book.bidLevelCount() << " bid levels, "
              << book.askLevelCount() << " ask levels, "
              << book.totalOrderCount() << " total orders\n";

    // ── Post-benchmark invariant check ─────────────
    std::string violation = ob::checkInvariants(book);
    if (violation.empty()) {
        std::cout << "\n✓ All invariants hold after benchmark.\n";
    } else {
        std::cout << "\n✗ INVARIANT VIOLATION: " << violation << "\n";
        return 1;
    }

    std::cout << "\n── Methodology Notes ──────────────────\n";
    std::cout << "• Timer: std::chrono::steady_clock\n";
    std::cout << "• Measurement: outside processEvent() call\n";
    std::cout << "• Warmup: " << WARMUP_EVENTS << " events (not measured)\n";
    std::cout << "• No allocation/IO during measurement\n";
    std::cout << "• Percentiles: computed by sorting all samples\n";
    std::cout << "• No overhead subtraction applied\n";

    return 0;
}
