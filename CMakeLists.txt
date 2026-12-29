cmake_minimum_required(VERSION 3.28)
project(tickstack CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()
add_compile_options(-Wall -Wextra -Wpedantic)

# M3 note: eBPF compiles (clang -target bpf) need Debian multiarch asm headers:
#   clang -O2 -g -target bpf -I/usr/include/x86_64-linux-gnu -c foo.c -o foo.o

find_package(Threads REQUIRED)

enable_testing()

add_executable(itch_replay tools/replay.cpp)
target_include_directories(itch_replay PRIVATE src)

add_executable(book_bench tools/book_bench.cpp)
target_include_directories(book_bench PRIVATE src)

add_executable(itch_churn tools/churn.cpp)
target_include_directories(itch_churn PRIVATE src)

add_executable(tick_fuzz tests/fuzz.cpp)
target_include_directories(tick_fuzz PRIVATE src tests)

add_executable(tick_golden tests/golden.cpp)
target_include_directories(tick_golden PRIVATE src)

add_executable(tick_fuzz_match tests/fuzz_match.cpp)
target_include_directories(tick_fuzz_match PRIVATE src tests)

add_executable(tick_determinism tests/determinism.cpp)
target_include_directories(tick_determinism PRIVATE src)

add_executable(tick_spsc_test tests/spsc_test.cpp)
target_include_directories(tick_spsc_test PRIVATE src)
target_link_libraries(tick_spsc_test PRIVATE Threads::Threads)

add_executable(bench_sharded tools/bench_sharded.cpp)
target_include_directories(bench_sharded PRIVATE src)
target_link_libraries(bench_sharded PRIVATE Threads::Threads)

add_executable(tick_fuzz_sharded tests/fuzz_sharded.cpp)
target_include_directories(tick_fuzz_sharded PRIVATE src tests)

# Data-free tests: everything below generates its own stream, so CI needs no
# Nasdaq day on disk. tick_golden and tick_determinism need real captured data
# and stay manual.
add_test(NAME fuzz_book COMMAND tick_fuzz 2000000)
add_test(NAME fuzz_match COMMAND tick_fuzz_match 20000)
add_test(NAME fuzz_sharded COMMAND tick_fuzz_sharded 20000)
add_test(NAME spsc_ring COMMAND tick_spsc_test)
