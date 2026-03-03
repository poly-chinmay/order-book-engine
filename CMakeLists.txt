cmake_minimum_required(VERSION 3.14)
project(order-book-engine LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# ── Optimization flags ──────────────────────────────
set(CMAKE_CXX_FLAGS_RELEASE "-O3 -march=native -DNDEBUG")

# ── Strict warnings (build discipline) ─────────────
add_compile_options(-Wall -Wextra -Wpedantic -Werror)

# ── Include paths ───────────────────────────────────
include_directories(${CMAKE_SOURCE_DIR}/include)

# ── Core library ────────────────────────────────────
add_library(orderbook_core
    src/order_book.cpp
)

# ── Main executable (demo) ──────────────────────────
add_executable(orderbook src/main.cpp)
target_link_libraries(orderbook orderbook_core)

# ── CLI executable ──────────────────────────────────
add_executable(ob_cli src/cli_main.cpp)
target_link_libraries(ob_cli orderbook_core)

# ── Tests ───────────────────────────────────────────
enable_testing()

add_executable(test_basic tests/test_basic.cpp)
target_link_libraries(test_basic orderbook_core)
add_test(NAME BasicTests COMMAND test_basic)

add_executable(test_replay tests/test_replay.cpp)
target_link_libraries(test_replay orderbook_core)
add_test(NAME ReplayTests COMMAND test_replay)

add_executable(test_fuzz tests/test_fuzz.cpp)
target_link_libraries(test_fuzz orderbook_core)
add_test(NAME FuzzTests COMMAND test_fuzz)

add_executable(test_cli tests/test_cli.cpp)
target_link_libraries(test_cli orderbook_core)
add_test(NAME CLITests COMMAND test_cli)

add_executable(test_regression tests/test_regression.cpp)
target_link_libraries(test_regression orderbook_core)
add_test(NAME RegressionTests COMMAND test_regression)

add_executable(test_mpsc tests/test_mpsc.cpp)
target_link_libraries(test_mpsc orderbook_core)
target_link_libraries(test_mpsc pthread)
add_test(NAME MPSCTests COMMAND test_mpsc)

add_executable(test_concurrent tests/test_concurrent.cpp)
target_link_libraries(test_concurrent orderbook_core)
target_link_libraries(test_concurrent pthread)
add_test(NAME ConcurrentTests COMMAND test_concurrent)

add_executable(test_snapshot tests/test_snapshot.cpp)
target_link_libraries(test_snapshot orderbook_core)
target_link_libraries(test_snapshot pthread)
add_test(NAME SnapshotTests COMMAND test_snapshot)

# ── Benchmarks ──────────────────────────────────────
add_executable(bench_latency benchmarks/bench_latency.cpp)
target_link_libraries(bench_latency orderbook_core)

add_executable(bench_concurrent benchmarks/bench_concurrent.cpp)
target_link_libraries(bench_concurrent orderbook_core)
target_link_libraries(bench_concurrent pthread)
