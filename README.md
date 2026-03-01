# Order Book Engine

A deterministic, exchange-grade limit order book engine in C++17.

Built through 7 controlled stages with formal invariant verification, property-based fuzz testing, and cache-aware memory optimization.

## Features

- **Deterministic matching** — strict price-time priority, FIFO within levels
- **Contiguous order pool** — zero heap allocations per order in steady state
- **Replay harness** — byte-identical trade logs across runs
- **Invariant fuzzer** — 7 structural properties verified after every mutation
- **Sub-microsecond latency** — P50: 83ns, P99: 458ns (100K event benchmark)
- **CLI with file-based input** — reproducible event streams

## Build

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
```

## Run

```bash
# Demo
./build/orderbook

# Run event file
./build/ob_cli run tests/sample_events.txt

# Verify deterministic replay
./build/ob_cli replay tests/sample_events.txt

# Generate random events
./build/ob_cli generate 1000 > events.txt
```

## Test

```bash
./build/test_basic     # 24 unit tests
./build/test_replay    # 9 replay tests
./build/test_fuzz      # 13 fuzz stress tests (100K+ events)
./build/test_cli       # 11 CLI/parser tests
```

## Benchmark

```bash
./build/bench_latency
```

## Event File Format

```
# Comments start with #
ADD|1|SELL|100|10
ADD|2|BUY|100|5
CANCEL|1
```

## Architecture

```
include/
├── types.hpp          # OrderId, Price, Quantity, Sequence
├── order.hpp          # Order struct
├── order_event.hpp    # OrderEvent (Add/Cancel)
├── trade_event.hpp    # TradeEvent
├── order_pool.hpp     # Contiguous pool + intrusive linked list
├── order_book.hpp     # OrderBook class
├── replay.hpp         # Deterministic replay harness
├── fuzz.hpp           # Property-based invariant fuzzer
├── latency.hpp        # Timer + histogram
└── cli.hpp            # File parser + serializer
```

## Guarantees

1. Strict price priority
2. Strict FIFO within price levels
3. Monotonic sequence-based time priority
4. No floating-point arithmetic
5. Deterministic replay stability
6. No hidden nondeterminism
7. No empty price levels
8. Order index integrity
9. Aggregate quantity correctness
10. No undefined behavior

## License

MIT
