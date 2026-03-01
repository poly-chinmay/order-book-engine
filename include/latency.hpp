#pragma once

// ── Latency Instrumentation ────────────────────────
//
// Design principles:
//  1. Measurement OUTSIDE the hot loop — we time the full
//     addOrder/cancelOrder call, not individual steps within.
//  2. Histogram-based — capture every sample, compute percentiles.
//  3. rdtsc-based timing — sub-nanosecond resolution, no syscall.
//  4. No allocation during measurement — pre-allocated buffer.
//  5. Determinism preserved — instrumentation is read-only.
//
// Methodology:
//  - Each call to addOrder/cancelOrder is surrounded by
//    rdtsc readings (or steady_clock as fallback).
//  - Samples are stored in a pre-allocated vector.
//  - After the run, percentiles are computed by sorting.
//  - Results reported as nanoseconds.

#include <vector>
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <iomanip>
#include <string>
#include <cmath>

namespace ob {

// ── High-resolution timer ──────────────────────────
// Uses steady_clock for portability. On x86, could be
// replaced with __rdtsc() for tighter measurements.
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
// Pre-allocated sample buffer. No allocation during recording.
class LatencyHistogram {
public:
    explicit LatencyHistogram(size_t capacity = 1000000) {
        samples_.reserve(capacity);
    }

    void record(uint64_t nanos) {
        samples_.push_back(nanos);
    }

    void clear() { samples_.clear(); }
    size_t count() const { return samples_.size(); }

    // ── Compute percentiles by sorting ─────────────
    // Must be called after all samples are recorded.
    // NOT called in hot path.
    struct Stats {
        uint64_t min;
        uint64_t max;
        uint64_t median;   // P50
        uint64_t p90;
        uint64_t p99;
        uint64_t p999;
        double   mean;
        size_t   count;
    };

    Stats compute() {
        if (samples_.empty()) {
            return { 0, 0, 0, 0, 0, 0, 0.0, 0 };
        }

        std::sort(samples_.begin(), samples_.end());

        size_t n = samples_.size();
        double sum = 0;
        for (auto s : samples_) sum += s;

        return Stats{
            samples_.front(),
            samples_.back(),
            percentile(50),
            percentile(90),
            percentile(99),
            percentile(99.9),
            sum / n,
            n
        };
    }

    // ── Pretty-print results ───────────────────────
    static void printStats(const std::string& label, const Stats& s) {
        std::cout << "\n┌─────────────────────────────────────┐\n";
        std::cout << "│  " << std::left << std::setw(35) << label << "│\n";
        std::cout << "├─────────────────────────────────────┤\n";
        std::cout << "│  Samples: " << std::setw(25) << s.count << "│\n";
        std::cout << "│  Min:     " << std::setw(22) << s.min << " ns │\n";
        std::cout << "│  P50:     " << std::setw(22) << s.median << " ns │\n";
        std::cout << "│  P90:     " << std::setw(22) << s.p90 << " ns │\n";
        std::cout << "│  P99:     " << std::setw(22) << s.p99 << " ns │\n";
        std::cout << "│  P99.9:   " << std::setw(22) << s.p999 << " ns │\n";
        std::cout << "│  Max:     " << std::setw(22) << s.max << " ns │\n";
        std::cout << "│  Mean:    " << std::setw(22) << std::fixed
                  << std::setprecision(1) << s.mean << " ns │\n";
        std::cout << "└─────────────────────────────────────┘\n";
    }

private:
    std::vector<uint64_t> samples_;

    uint64_t percentile(double pct) const {
        if (samples_.empty()) return 0;
        size_t idx = static_cast<size_t>(
            std::ceil(pct / 100.0 * samples_.size()) - 1
        );
        idx = std::min(idx, samples_.size() - 1);
        return samples_[idx];
    }
};

} // namespace ob
