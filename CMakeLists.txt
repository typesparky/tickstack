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

add_executable(itch_replay tools/replay.cpp)
target_include_directories(itch_replay PRIVATE src)

add_executable(book_bench tools/book_bench.cpp)
target_include_directories(book_bench PRIVATE src)

add_executable(tick_fuzz tests/fuzz.cpp)
target_include_directories(tick_fuzz PRIVATE src tests)

add_executable(tick_golden tests/golden.cpp)
target_include_directories(tick_golden PRIVATE src)
