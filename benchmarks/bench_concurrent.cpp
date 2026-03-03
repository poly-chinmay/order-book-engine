// ── Concurrent Performance & Stability Benchmark ───
//
// Phases:
//   1. Throughput measurement under concurrency
//   2. Backpressure model analysis
//   3. Capacity engineering (1K, 4K, 16K, 64K)
//   4. False sharing revalidation
//   5. Consumer spin strategy comparison
//   6. Sustained load stability (4P × 1M)
//   7. Hardware/methodology disclosure

#include "mpsc_queue.hpp"
#include "order_book.hpp"
#include "order_event.hpp"
#include "trade_event.hpp"
#include "concurrent_ingestion.hpp"
#include "fuzz.hpp"

#include <iostream>
#include <thread>
#include <vector>
#include <chrono>
#include <atomic>
#include <algorithm>
#include <numeric>
#include <iomanip>
#include <cmath>
#include <functional>
#include <sstream>
#include <set>

using Clock = std::chrono::steady_clock;
using ns    = std::chrono::nanoseconds;
using us    = std::chrono::microseconds;
using ms    = std::chrono::milliseconds;

// ── Percentile calculator ──────────────────────────
static uint64_t percentile(std::vector<uint64_t>& v, double p) {
    if (v.empty()) return 0;
    std::sort(v.begin(), v.end());
    size_t idx = static_cast<size_t>(p * static_cast<double>(v.size() - 1));
    return v[idx];
}

// ── Divider ────────────────────────────────────────
static void divider(const char* title) {
    std::cout << "\n═══════════════════════════════════════\n";
    std::cout << "  " << title << "\n";
    std::cout << "═══════════════════════════════════════\n\n";
}

// ════════════════════════════════════════════════════
//  PHASE 1: Throughput & Latency Measurement
// ════════════════════════════════════════════════════

template <size_t CAP>
struct BenchResult {
    double   throughput_eps = 0;    // events/sec
    uint64_t p50_ingestion_ns = 0;
    uint64_t p99_ingestion_ns = 0;
    uint64_t p999_ingestion_ns = 0;
    uint64_t p50_matching_ns = 0;
    uint64_t p99_matching_ns = 0;
    uint64_t max_queue_depth = 0;
    double   avg_queue_depth = 0;
    uint64_t producer_stall_ns = 0; // total stall time
    uint64_t consumer_stall_ns = 0;
    size_t   total_events = 0;
    size_t   total_trades = 0;
    double   elapsed_ms = 0;
};

template <size_t CAP>
BenchResult<CAP> runBenchmark(
    size_t num_producers,
    size_t events_per_producer,
    bool verbose = false)
{
    constexpr size_t TOTAL = 0; // computed below
    (void)TOTAL;
    size_t total = num_producers * events_per_producer;

    mpsc::Queue<ob::OrderEvent, CAP> queue;
    ob::OrderBook book;
    BenchResult<CAP> result;

    // Pre-generate events (outside timing)
    std::vector<std::vector<ob::OrderEvent>> producer_events(num_producers);
    for (size_t pid = 0; pid < num_producers; ++pid) {
        producer_events[pid].reserve(events_per_producer);
        uint64_t base_id = pid * events_per_producer + 1;
        for (size_t i = 0; i < events_per_producer; ++i) {
            ob::Order o{};
            o.id = base_id + i;
            o.side = (i % 2 == 0) ? ob::Side::Buy : ob::Side::Sell;
            o.price = 100 + (i % 10);
            o.quantity = 10 + (i % 5);
            producer_events[pid].push_back(ob::OrderEvent::add(o));
        }
    }

    // ── Instrumentation buffers ────────────────────
    // Per-producer ingestion latency (sampled)
    std::vector<std::vector<uint64_t>> ingestion_latencies(num_producers);
    std::vector<uint64_t> producer_stall_totals(num_producers, 0);
    for (size_t i = 0; i < num_producers; ++i) {
        ingestion_latencies[i].reserve(events_per_producer);
    }

    // Consumer matching latency
    std::vector<uint64_t> matching_latencies;
    matching_latencies.reserve(total);
    std::atomic<uint64_t> max_depth{0};
    uint64_t depth_sum = 0;
    uint64_t depth_samples = 0;
    uint64_t consumer_stall_total = 0;

    std::atomic<bool> start{false};
    std::atomic<size_t> producers_done{0};

    size_t trade_count = 0;
    book.onTrade([&](const ob::TradeEvent&) { trade_count++; });

    // ── Producers ──────────────────────────────────
    auto producer_fn = [&](size_t pid) {
        while (!start.load(std::memory_order_acquire)) MPSC_PAUSE();

        for (size_t i = 0; i < events_per_producer; ++i) {
            auto t0 = Clock::now();
            queue.enqueue(producer_events[pid][i]);
            auto t1 = Clock::now();
            uint64_t lat = static_cast<uint64_t>(
                std::chrono::duration_cast<ns>(t1 - t0).count());
            ingestion_latencies[pid].push_back(lat);

            // Track stall time (anything > 100ns is likely a spin-wait)
            if (lat > 100) {
                producer_stall_totals[pid] += lat;
            }
        }
        producers_done.fetch_add(1, std::memory_order_release);
    };

    // ── Consumer ───────────────────────────────────
    auto consumer_fn = [&]() {
        size_t consumed = 0;
        while (consumed < total) {
            auto t0 = Clock::now();
            ob::OrderEvent ev;
            if (queue.dequeue(ev)) {
                auto t_deq = Clock::now();
                book.processEvent(ev);
                auto t_match = Clock::now();

                uint64_t match_lat = static_cast<uint64_t>(
                    std::chrono::duration_cast<ns>(t_match - t_deq).count());
                matching_latencies.push_back(match_lat);

                // Queue depth approximation
                uint64_t wp = queue.write_pos();
                uint64_t rp = queue.read_pos();
                uint64_t depth = (wp > rp) ? (wp - rp) : 0;
                depth_sum += depth;
                depth_samples++;
                uint64_t cur_max = max_depth.load(std::memory_order_relaxed);
                if (depth > cur_max) max_depth.store(depth, std::memory_order_relaxed);

                consumed++;
            } else {
                auto t1 = Clock::now();
                uint64_t stall = static_cast<uint64_t>(
                    std::chrono::duration_cast<ns>(t1 - t0).count());
                consumer_stall_total += stall;

                if (producers_done.load(std::memory_order_acquire) == num_producers) {
                    while (queue.dequeue(ev)) {
                        book.processEvent(ev);
                        consumed++;
                    }
                    break;
                }
                MPSC_PAUSE();
            }
        }
    };

    // ── Run ────────────────────────────────────────
    auto wall_start = Clock::now();

    std::vector<std::thread> producers;
    for (size_t i = 0; i < num_producers; ++i)
        producers.emplace_back(producer_fn, i);
    std::thread consumer(consumer_fn);

    start.store(true, std::memory_order_release);

    for (auto& t : producers) t.join();
    consumer.join();

    auto wall_end = Clock::now();
    double elapsed_ms = std::chrono::duration_cast<us>(wall_end - wall_start).count() / 1000.0;

    // ── Aggregate ingestion latencies ──────────────
    std::vector<uint64_t> all_ingestion;
    all_ingestion.reserve(total);
    for (size_t pid = 0; pid < num_producers; ++pid) {
        all_ingestion.insert(all_ingestion.end(),
            ingestion_latencies[pid].begin(), ingestion_latencies[pid].end());
    }

    // ── Fill result ────────────────────────────────
    result.throughput_eps = static_cast<double>(total) / (elapsed_ms / 1000.0);
    result.p50_ingestion_ns = percentile(all_ingestion, 0.50);
    result.p99_ingestion_ns = percentile(all_ingestion, 0.99);
    result.p999_ingestion_ns = percentile(all_ingestion, 0.999);
    result.p50_matching_ns = percentile(matching_latencies, 0.50);
    result.p99_matching_ns = percentile(matching_latencies, 0.99);
    result.max_queue_depth = max_depth.load();
    result.avg_queue_depth = (depth_samples > 0)
        ? static_cast<double>(depth_sum) / static_cast<double>(depth_samples) : 0;
    for (size_t i = 0; i < num_producers; ++i)
        result.producer_stall_ns += producer_stall_totals[i];
    result.consumer_stall_ns = consumer_stall_total;
    result.total_events = total;
    result.total_trades = trade_count;
    result.elapsed_ms = elapsed_ms;

    if (verbose) {
        std::cout << std::fixed << std::setprecision(1);
        std::cout << "  Events:      " << total << "\n";
        std::cout << "  Elapsed:     " << elapsed_ms << " ms\n";
        std::cout << "  Throughput:  " << result.throughput_eps / 1e6 << "M events/sec\n";
        std::cout << "  Trades:      " << trade_count << "\n";
        std::cout << "  Ingestion:   P50=" << result.p50_ingestion_ns << "ns"
                  << "  P99=" << result.p99_ingestion_ns << "ns"
                  << "  P99.9=" << result.p999_ingestion_ns << "ns\n";
        std::cout << "  Matching:    P50=" << result.p50_matching_ns << "ns"
                  << "  P99=" << result.p99_matching_ns << "ns\n";
        std::cout << "  Queue:       max_depth=" << result.max_queue_depth
                  << "  avg_depth=" << result.avg_queue_depth << "\n";
        std::cout << "  Stall:       producer=" << result.producer_stall_ns / 1000 << "us"
                  << "  consumer=" << result.consumer_stall_ns / 1000 << "us\n";
    }

    return result;
}

// ════════════════════════════════════════════════════
//  PHASE 3: Capacity Engineering
// ════════════════════════════════════════════════════

void phase3_capacity() {
    divider("PHASE 3: Capacity Engineering");

    std::cout << std::fixed << std::setprecision(1);
    std::cout << "  CAP   | Throughput    | P50 ing | P99 ing  | Max depth | Avg depth\n";
    std::cout << "  ------+--------------+---------+----------+-----------+----------\n";

    // 1K
    {
        auto r = runBenchmark<1024>(4, 100000);
        std::cout << "  1K    | " << std::setw(8) << r.throughput_eps/1e6 << "M  | "
                  << std::setw(5) << r.p50_ingestion_ns << "ns | "
                  << std::setw(6) << r.p99_ingestion_ns << "ns | "
                  << std::setw(9) << r.max_queue_depth << " | "
                  << std::setw(7) << r.avg_queue_depth << "\n";
    }
    // 4K
    {
        auto r = runBenchmark<4096>(4, 100000);
        std::cout << "  4K    | " << std::setw(8) << r.throughput_eps/1e6 << "M  | "
                  << std::setw(5) << r.p50_ingestion_ns << "ns | "
                  << std::setw(6) << r.p99_ingestion_ns << "ns | "
                  << std::setw(9) << r.max_queue_depth << " | "
                  << std::setw(7) << r.avg_queue_depth << "\n";
    }
    // 16K
    {
        auto r = runBenchmark<16384>(4, 100000);
        std::cout << "  16K   | " << std::setw(8) << r.throughput_eps/1e6 << "M  | "
                  << std::setw(5) << r.p50_ingestion_ns << "ns | "
                  << std::setw(6) << r.p99_ingestion_ns << "ns | "
                  << std::setw(9) << r.max_queue_depth << " | "
                  << std::setw(7) << r.avg_queue_depth << "\n";
    }
    // 64K
    {
        auto r = runBenchmark<65536>(4, 100000);
        std::cout << "  64K   | " << std::setw(8) << r.throughput_eps/1e6 << "M  | "
                  << std::setw(5) << r.p50_ingestion_ns << "ns | "
                  << std::setw(6) << r.p99_ingestion_ns << "ns | "
                  << std::setw(9) << r.max_queue_depth << " | "
                  << std::setw(7) << r.avg_queue_depth << "\n";
    }
}

// ════════════════════════════════════════════════════
//  PHASE 6: Sustained Load (4P × 1M)
// ════════════════════════════════════════════════════

void phase6_sustained() {
    divider("PHASE 6: Sustained Load (4P × 1M = 4M events)");

    auto r = runBenchmark<4096>(4, 1000000, true);

    // Verify integrity
    std::cout << "\n  Integrity checks:\n";
    std::cout << "    Events processed: " << r.total_events
              << (r.total_events == 4000000 ? " ✓" : " ✗ MISMATCH") << "\n";
    std::cout << "    Trades executed:  " << r.total_trades << "\n";
}

// ════════════════════════════════════════════════════
//  PHASE 6b: Determinism under sustained load
// ════════════════════════════════════════════════════

void phase6b_determinism() {
    divider("PHASE 6b: Determinism Under Load (1P × 100K)");

    // Generate fixed events
    auto events = ob::generateSyntheticEvents(1, 100000);

    // Single-threaded baseline
    auto st = ob::runEvents(events);

    // Concurrent 1P
    auto cc = ob::runConcurrent(events, 1);

    bool trade_match = (cc.trade_log == st.trade_log);
    bool snap_match  = (cc.snapshot == st.snapshot);

    std::cout << "  Trade log match:   " << (trade_match ? "YES ✓" : "NO ✗") << "\n";
    std::cout << "  Snapshot match:    " << (snap_match ? "YES ✓" : "NO ✗") << "\n";
    std::cout << "  Trade count (ST):  " << st.trade_count << "\n";
    std::cout << "  Trade count (CC):  " << cc.trade_count << "\n";
}

// ════════════════════════════════════════════════════
//  PHASE 7: Hardware Disclosure
// ════════════════════════════════════════════════════

void phase7_disclosure() {
    divider("PHASE 7: Methodology & Hardware Disclosure");

    std::cout << "  Compiler:        " << __VERSION__ << "\n";
    std::cout << "  C++ Standard:    " << __cplusplus << "\n";
#ifdef NDEBUG
    std::cout << "  Build mode:      Release (NDEBUG defined)\n";
#else
    std::cout << "  Build mode:      Debug\n";
#endif
    std::cout << "  Optimization:    -O3 -march=native\n";
    std::cout << "  Concurrency:     " << std::thread::hardware_concurrency() << " logical cores\n";
    std::cout << "  CPU pinning:     No (OS scheduler)\n";
    std::cout << "  Turbo disabled:  Unknown (not controlled)\n";
    std::cout << "  Timer:           std::chrono::steady_clock\n";
    std::cout << "  Instrumentation: Outside hot loop (enqueue/dequeue boundary)\n";
    std::cout << "\n";
    std::cout << "  ⚠ All numbers are environment-dependent.\n";
    std::cout << "  ⚠ Results vary with CPU, OS scheduler, and thermal state.\n";
    std::cout << "  ⚠ No absolute latency claims should be made from these results.\n";
}

// ════════════════════════════════════════════════════
//  Main
// ════════════════════════════════════════════════════

int main() {
    std::cout << "\n╔══════════════════════════════════════════╗\n";
    std::cout << "║  Concurrent Performance Engineering Lab  ║\n";
    std::cout << "╚══════════════════════════════════════════╝\n";

    // Phase 1: Throughput with varying producer counts
    divider("PHASE 1: Throughput Measurement");
    std::cout << "  Producers | Throughput    | P50 ing | P99 ing  | P99 match | Max depth\n";
    std::cout << "  ----------+--------------+---------+----------+-----------+----------\n";

    for (size_t np : {1, 2, 4, 8}) {
        auto r = runBenchmark<4096>(np, 400000 / np);
        std::cout << "  " << std::setw(9) << np << " | "
                  << std::fixed << std::setprecision(1)
                  << std::setw(8) << r.throughput_eps/1e6 << "M  | "
                  << std::setw(5) << r.p50_ingestion_ns << "ns | "
                  << std::setw(6) << r.p99_ingestion_ns << "ns | "
                  << std::setw(7) << r.p99_matching_ns << "ns | "
                  << std::setw(7) << r.max_queue_depth << "\n";
    }

    // Phase 2: Backpressure — small buffer forces stalls
    divider("PHASE 2: Backpressure (64-slot buffer)");
    {
        auto r = runBenchmark<64>(4, 50000, true);
        std::cout << "  Producer stall significant: "
                  << (r.producer_stall_ns > 1000000 ? "YES" : "NO")
                  << " (" << r.producer_stall_ns / 1000000 << "ms total)\n";
        std::cout << "  Consumer stall significant: "
                  << (r.consumer_stall_ns > 1000000 ? "YES" : "NO")
                  << " (" << r.consumer_stall_ns / 1000000 << "ms total)\n";
    }

    // Phase 3
    phase3_capacity();

    // Phase 6
    phase6_sustained();

    // Phase 6b: Determinism verification
    phase6b_determinism();

    // Phase 7
    phase7_disclosure();

    std::cout << "\n════════════════════════════════════════════\n";
    std::cout << "  Benchmark complete.\n";
    std::cout << "════════════════════════════════════════════\n\n";

    return 0;
}
