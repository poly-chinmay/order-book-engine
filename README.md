# Order Book Engine

A deterministic, single-threaded limit order book engine in C++17.

Built through 7 controlled stages with formal invariant verification, property-based fuzz testing, and cache-aware memory optimization.

## Design Philosophy

**Correctness over performance.** Every design decision prioritizes determinism and structural integrity. Identical input streams produce byte-identical trade logs and book snapshots across runs. This is verified by automated replay and property-based fuzzing after every structural mutation.

## Features

- **Deterministic matching** — strict price-time priority, FIFO within price levels
- **Contiguous order pool** — intrusive linked list backed by `std::vector`, zero heap allocations per order in steady state
- **Replay harness** — byte-identical trade log and snapshot verification across runs
- **Invariant fuzzer** — 7 structural properties verified after every mutation (280K+ events tested)
- **Latency instrumentation** — measured percentiles (P50/P90/P99/P99.9) with documented methodology
- **CLI with file-based input** — reproducible event streams, strict parsing, canonical output format

## Build

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
```

Requires C++17. Tested with AppleClang and GCC.

## CLI Usage

```bash
# Process event file, output canonical trade log
./build/ob_cli --input tests/sample_events.txt

# Process with latency measurement
./build/ob_cli --input tests/sample_events.txt --latency

# Verify deterministic replay (run twice, compare)
./build/ob_cli --input tests/sample_events.txt --replay-verify

# Generate random events to stdout
./build/ob_cli --generate 1000 --seed 42
```

## Test Suites

```bash
./build/test_basic     # 24 unit tests (matching, cancellation, edge cases)
./build/test_replay    # 9 replay determinism tests
./build/test_fuzz      # 13 invariant stress tests (100K+ events)
./build/test_cli       # 24 CLI/parser tests (malformed input, round-trip, 50K file)
```

70 total tests.

## Benchmark

```bash
./build/bench_latency
```

Runs 10K warmup events (unmeasured) + 100K measured events. Reports P50/P90/P99/P99.9 latency via `std::chrono::steady_clock`. Results vary by hardware, CPU load, and thermal state. Timer overhead (~50ns per sample) is not subtracted. See `benchmarks/bench_latency.cpp` for full methodology.

## Event File Format

Pipe-delimited, one event per line. Case-sensitive. Strict parsing (fail-fast on first error).

```
# Comments start with #
ADD|1|SELL|100|10
ADD|2|BUY|100|5
CANCEL|1
```

Trade log output:
```
TRADE|1|2|100|5
```

## Architecture

```
include/
├── types.hpp          # OrderId, Price, Quantity, Sequence (all uint64_t)
├── order.hpp          # Order struct (value type)
├── order_event.hpp    # OrderEvent (Add/Cancel)
├── trade_event.hpp    # TradeEvent (resting/incoming/price/qty)
├── order_pool.hpp     # Contiguous pool + intrusive linked list
├── order_book.hpp     # OrderBook class (matching engine core)
├── replay.hpp         # Deterministic replay harness
├── fuzz.hpp           # Property-based invariant fuzzer
├── latency.hpp        # Timer + percentile histogram
└── cli.hpp            # File parser + event serializer
```

## Verified Invariants

These properties are checked by the fuzz harness after every event in stress tests:

1. Strict price priority (best bid < best ask)
2. Strict FIFO within price levels (sequence order)
3. No empty price levels in book maps
4. Order index consistency (lookup ↔ pool)
5. Aggregate quantity correctness per level
6. No dangling pool references (all active)
7. No duplicate order IDs in book

## Known Limitations

- **Single-threaded only.** No thread safety. All operations must be serialized.
- **Single symbol.** One order book per `OrderBook` instance.
- **Duplicate order IDs.** The engine does not reject duplicate IDs on ADD. A second ADD with the same ID overwrites the lookup entry, making the first order unreachable for cancellation.
- **No persistence.** In-memory only. No WAL or snapshot-to-disk.
- **No network layer.** CLI-based input only.

## License

MIT
