// Sharded-engine pipeline benchmark: replay an OUCH command log through
//   (a) one thread, one match::EngineFast          — the M2 baseline
//   (b) feeder thread + W shard workers fed by lock-free SPSC rings
//
// (b) is the institutional shape: symbol-partitioned matching, one writer
// per shard, lock-free handoff between gateway and matching threads.
// Note: stub commands cost nanoseconds, so the ring hop is a visible
// fraction of per-command time here; on real feeds (decode + book + risk)
// the hop amortizes away. Run modes separately for clean ru_maxrss.
//
//   bench_sharded <log> [workers=3] [mode=single|sharded]
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>
#include <memory>

#include "lockfree/spsc_ring.hpp"
#include "match/engine.hpp"
#include "match/sharded.hpp"
#include "ouch.hpp"

struct Cmd {
  unsigned char b[26];
  uint8_t len;
  uint8_t shard;
};

int main(int argc, char** argv) {
  const char* path = argc > 1 ? argv[1] : "tests/data/match_2m.log";
  const int workers = argc > 2 ? std::atoi(argv[2]) : 3;
  std::string mode = argc > 3 ? argv[3] : "both";

  int fd = open(path, O_RDONLY);
  if (fd < 0) { std::fprintf(stderr, "cannot open %s\n", path); return 2; }
  struct stat st;
  if (fstat(fd, &st) != 0) { std::fprintf(stderr, "cannot stat\n"); return 2; }
  const size_t size = size_t(st.st_size);
  const unsigned char* base = static_cast<const unsigned char*>(
      mmap(nullptr, size, PROT_READ, MAP_PRIVATE, fd, 0));
  close(fd);
  if (base == MAP_FAILED) { std::fprintf(stderr, "cannot mmap\n"); return 2; }

  // Decode the log into command records once (identical workload per mode).
  std::vector<Cmd> cmds;
  {
    const unsigned char* p = base;
    const unsigned char* end = base + size;
    match::EngineFast warm;  // validate the stream while copying
    while (p < end) {
      const size_t L = ouch::len_in(*p);
      if (L == 0 || p + L > end) break;
      if (!ouch::apply_command(warm, p, L).accepted) break;
      Cmd c;
      std::memcpy(c.b, p, L);
      c.len = static_cast<uint8_t>(L);
      c.shard = 0;
      cmds.push_back(c);
      p += L;
    }
  }
  const uint64_t n = cmds.size();
  std::fprintf(stderr, "log commands: %llu\n", (unsigned long long)n);

  auto run_single = [&] {
    match::EngineFast e;
    const auto t0 = std::chrono::steady_clock::now();
    for (const Cmd& c : cmds) (void)ouch::apply_command(e, c.b, c.len);
    const auto t1 = std::chrono::steady_clock::now();
    const double ns = double(std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count());
    std::printf("single cmds_per_s %.0f ns_per_cmd %.1f\n", double(n) / (ns / 1e9), ns / double(n));
  };

  auto run_sharded = [&] {
    std::vector<match::EngineFast> engines(static_cast<size_t>(workers));
    std::vector<std::unique_ptr<lockfree::SpscRing<Cmd>>> rings;
    for (int i = 0; i < workers; ++i) rings.push_back(std::make_unique<lockfree::SpscRing<Cmd>>(1u << 14));

    std::atomic<uint64_t> consumed{0};
    std::atomic<bool> fed{false};
    std::vector<std::thread> workers_t;
    const auto t0 = std::chrono::steady_clock::now();
    for (int w = 0; w < workers; ++w) {
      workers_t.emplace_back([&, w] {
        lockfree::SpscRing<Cmd>& ring = *rings[size_t(w)];
        Cmd c;
        for (;;) {
          while (!ring.try_pop(c)) {
            if (fed.load(std::memory_order_acquire) && ring.size() == 0) return;
          }
          (void)ouch::apply_command(engines[size_t(w)], c.b, c.len);
          consumed.fetch_add(1, std::memory_order_relaxed);
        }
      });
    }
    // feeder: route by stock (E) or ref table (X/R), push to the shard ring
    std::unordered_map<uint64_t, size_t> ref_route;
    for (const Cmd& c0 : cmds) {
      Cmd c = c0;
      size_t s = 0;
      if (c.b[0] == 'E') {
        s = match::route_stock(itch::be64(c.b + 9), size_t(workers));
        ref_route[itch::be64(c.b + 1)] = s;
      } else {
        const auto it = ref_route.find(itch::be64(c.b + 1));
        if (it != ref_route.end()) s = it->second;
      }
      c.shard = static_cast<uint8_t>(s);
      while (!rings[s]->try_push(c)) {}
    }
    fed.store(true, std::memory_order_release);
    for (auto& t : workers_t) t.join();
    const auto t1 = std::chrono::steady_clock::now();
    const double ns = double(std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count());
    const uint64_t done = consumed.load();
    std::printf("sharded(%d) cmds_per_s %.0f ns_per_cmd %.1f consumed %llu/%llu\n",
                workers, double(done) / (ns / 1e9), ns / double(done),
                (unsigned long long)done, (unsigned long long)n);
  };

  auto run_single_umap = [&] {
    match::Engine e;
    const auto t0 = std::chrono::steady_clock::now();
    for (const Cmd& c : cmds) (void)ouch::apply_command(e, c.b, c.len);
    const auto t1 = std::chrono::steady_clock::now();
    const double ns = double(std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count());
    std::printf("single-umap cmds_per_s %.0f ns_per_cmd %.1f\n", double(n) / (ns / 1e9), ns / double(n));
  };
  if (mode == "single-umap") { run_single_umap(); }
  else {
    if (mode == "single" || mode == "both") run_single();
    if (mode == "sharded" || mode == "both") run_sharded();
  }
  if (mode == "sharded" || mode == "both") run_sharded();

  struct rusage ru;
  getrusage(RUSAGE_SELF, &ru);
  std::fprintf(stderr, "rss_max_kb %ld\n", ru.ru_maxrss);
  munmap(const_cast<unsigned char*>(base), size);
  return 0;
}
