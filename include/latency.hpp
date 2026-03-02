#pragma once

// ── Latency Instrumentation ────────────────────────
//
// Measurement discipline:
//
// 1. Timer: std::chrono::steady_clock
//    - Monotonic by standard guarantee — no backward jumps
//    - ~1ns precision (macOS mach_continuous_time / Linux clock_gettime)
//    - ~25ns overhead per call — constant, not data-dependent
//    - Immune to frequency scaling and turbo boost (wall-clock time)
//    - Portable (works on Apple Silicon and x86)
//
// 2. Placement: wrap ONLY processEvent() call
//    - No I/O, logging, allocation, or invariant checking inside region
//    - Pre-allocated sample buffer (reserve before measurement)
//
// 3. Warmup: first W events NOT measured
//    - Warms: L1/L2 cache, branch predictor, pool free-list, TLB
//    - Different seed from measurement stream
//
// 4. Percentiles: exact nearest-rank method on sorted samples
//    - No streaming approximation, no floating-point in final values
//    - P_k = samples[ceil(k/100 * N) - 1]
//
// 5. No overhead subtraction — reported numbers include ~50ns
//    of timer overhead. Relative comparisons remain accurate.

#include <vector>
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <iomanip>
#include <string>
#include <cmath>
#include <numeric>

namespace ob {

// ── Timer ──────────────────────────────────────────
// steady_clock: monotonic, portable, ~1ns precision.
// Two calls per measurement ≈ 50ns overhead (constant).
struct Timer {
    using clock = std::chrono::steady_clock;
    using time_point = clock::time_point;

    static time_point now() { return clock::now(); }

    static uint64_t nanosBetween(time_point start, time_point end) {
        return static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(end - start).count()
        );
    }
};

// ── Latency Histogram ──────────────────────────────
// Pre-allocated sample buffer. Zero allocation during recording.
// Exact percentile computation via full sort after measurement.
class LatencyHistogram {
public:
    explicit LatencyHistogram(size_t capacity) {
        samples_.reserve(capacity);
    }

    // Record a sample. MUST NOT exceed reserved capacity.
    // If capacity exceeded, vector will realloc and distort
    // subsequent measurements via cache eviction.
    void record(uint64_t nanos) {
        samples_.push_back(nanos);
    }

    void clear() { samples_.clear(); }
    size_t count() const { return samples_.size(); }

    // ── Statistics (computed AFTER measurement) ─────
    struct Stats {
        uint64_t min;
        uint64_t max;
        uint64_t p50;      // median
        uint64_t p90;
        uint64_t p99;
        uint64_t p999;     // P99.9
        uint64_t mean_ns;  // integer mean (no float in output)
        size_t   count;
    };

    // Sort and compute all percentiles at once.
    // O(N log N). Must only be called after all recording is done.
    Stats compute() {
        if (samples_.empty()) {
            return { 0, 0, 0, 0, 0, 0, 0, 0 };
        }

        std::sort(samples_.begin(), samples_.end());

        size_t n = samples_.size();

        // Integer mean: sum in uint64_t, divide.
        // For N=100K with max ~1ms per event, sum fits in uint64_t.
        uint64_t sum = 0;
        for (auto s : samples_) sum += s;

        return Stats{
            samples_.front(),
            samples_.back(),
            percentile(50.0),
            percentile(90.0),
            percentile(99.0),
            percentile(99.9),
            sum / n,       // integer division — no float rounding
            n
        };
    }

    // ── Formatted output ───────────────────────────
    static void printStats(const std::string& label, const Stats& s) {
        std::cout << "\n┌──────────────────────────────────────────┐\n";
        std::cout << "│  " << std::left << std::setw(40) << label << "│\n";
        std::cout << "├──────────────────────────────────────────┤\n";
        std::cout << "│  Samples:  " << std::setw(28) << s.count << " │\n";
        std::cout << "│  Min:      " << std::setw(24) << s.min   << " ns  │\n";
        std::cout << "│  P50:      " << std::setw(24) << s.p50   << " ns  │\n";
        std::cout << "│  P90:      " << std::setw(24) << s.p90   << " ns  │\n";
        std::cout << "│  P99:      " << std::setw(24) << s.p99   << " ns  │\n";
        std::cout << "│  P99.9:    " << std::setw(24) << s.p999  << " ns  │\n";
        std::cout << "│  Max:      " << std::setw(24) << s.max   << " ns  │\n";
        std::cout << "│  Mean:     " << std::setw(24) << s.mean_ns << " ns  │\n";
        std::cout << "└──────────────────────────────────────────┘\n";
    }

private:
    std::vector<uint64_t> samples_;

    // Nearest-rank percentile: P_k = samples[ceil(k/100 * N) - 1]
    // Returns integer nanosecond — no float in output.
    uint64_t percentile(double pct) const {
        size_t n = samples_.size();
        if (n == 0) return 0;
        size_t idx = static_cast<size_t>(std::ceil(pct / 100.0 * n)) - 1;
        idx = std::min(idx, n - 1);
        return samples_[idx];
    }
};

} // namespace ob
