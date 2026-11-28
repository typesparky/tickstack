// SPSC ring integrity: single-thread interleave sanity + a two-thread
// producer/consumer run over 4M items. The consumer must observe the exact
// producer sequence with nothing lost or duplicated — the property sharding
// needs between feeder and shard workers.
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <thread>

#include "lockfree/spsc_ring.hpp"

int main() {
  constexpr uint64_t N = 4'000'000;

  // single-thread: push/pop interleaved in one thread
  {
    lockfree::SpscRing<uint64_t> r(1024);
    for (uint64_t i = 0; i < 100000; ++i) {
      while (!r.try_push(i)) {}
      uint64_t v = ~0ULL;
      while (!r.try_pop(v)) {}
      if (v != i) { std::fprintf(stderr, "spsc FAIL single-thread at %llu: got %llu\n",
                                 (unsigned long long)i, (unsigned long long)v); return 1; }
    }
  }

  // two threads: strict sequence check
  {
    lockfree::SpscRing<uint64_t> r(4096);
    std::atomic<uint64_t> consumed{0};
    std::atomic<bool> fail{false};
    std::thread producer([&] {
      for (uint64_t i = 1; i <= N; ++i)
        while (!r.try_push(i)) {}
    });
    std::thread consumer([&] {
      uint64_t expect = 1, v = 0;
      while (expect <= N) {
        if (r.try_pop(v)) {
          if (v != expect) { fail = true; return; }
          ++expect;
        }
      }
    });
    producer.join();
    consumer.join();
    if (fail || consumed.load() != 0) { std::fprintf(stderr, "spsc FAIL sequence\n"); return 1; }
    if (r.size() != 0) { std::fprintf(stderr, "spsc FAIL residual %zu\n", r.size()); return 1; }
  }

  std::printf("spsc PASS items=%llu\n", (unsigned long long)N);
  return 0;
}
