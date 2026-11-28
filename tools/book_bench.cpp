// book_bench: pinned-prefix replay benchmark for the book-structure research.
//
//   book_bench <file> --max-msgs N [--variant NAME] [--warm-passes K]
//
// Prints one JSON object per line: pass 0 is cold (page cache), passes 1..K
// are warm. Score consumers use the warm lines only. RSS is the process peak
// (ru_maxrss) at print time. The digest is computed AFTER the timed loop and
// excludes it. The per-message loop below mirrors run_replay() exactly
// (same bounds checks, same counting) but dispatches through bench::IBook.
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>

#include "bench_registry.hpp"
#include "replay_lib.hpp"  // ReplayOut
#include "itch.hpp"

int main(int argc, char** argv) {
  if (argc < 2) {
    std::fprintf(stderr,
                 "usage: book_bench <file> --max-msgs N [--variant NAME] [--warm-passes K]\n");
    return 2;
  }
  const char* path = argv[1];
  const char* variant = "map_uum";
  uint64_t max_msgs = ~0ULL;
  int warm = 1;
  for (int i = 2; i < argc; ++i) {
    if (!std::strcmp(argv[i], "--max-msgs") && i + 1 < argc) max_msgs = std::strtoull(argv[++i], nullptr, 10);
    else if (!std::strcmp(argv[i], "--variant") && i + 1 < argc) variant = argv[++i];
    else if (!std::strcmp(argv[i], "--warm-passes") && i + 1 < argc) warm = std::atoi(argv[++i]);
    else { std::fprintf(stderr, "unknown arg %s\n", argv[i]); return 2; }
  }

  int fd = open(path, O_RDONLY);
  if (fd < 0) { std::fprintf(stderr, "cannot open %s\n", path); return 2; }
  struct stat st;
  if (fstat(fd, &st) != 0) { std::fprintf(stderr, "cannot stat %s\n", path); return 2; }
  const size_t size = size_t(st.st_size);
  void* m = mmap(nullptr, size, PROT_READ, MAP_PRIVATE, fd, 0);
  close(fd);
  if (m == MAP_FAILED) { std::fprintf(stderr, "cannot mmap %s\n", path); return 2; }
  madvise(m, size, MADV_SEQUENTIAL);
  const unsigned char* base = static_cast<const unsigned char*>(m);

  const bool prefix_mode = size != 0 && itch::len_of(base[0]) == 0;

  const bench::Factory make = bench::find(variant);
  if (!make) {
    std::fprintf(stderr, "unknown variant %s (registered:", variant);
    for (const std::string& n : bench::order()) std::fprintf(stderr, " %s", n.c_str());
    std::fprintf(stderr, ")\n");
    return 2;
  }

  for (int pass = 0; pass <= warm; ++pass) {
    std::unique_ptr<bench::IBook> b = make();
    ReplayOut o;
    const unsigned char* p = base;
    const unsigned char* end = base + size;
    const auto t0 = std::chrono::steady_clock::now();
    while (p < end && o.msgs < max_msgs) {
      if (prefix_mode) {
        if (end - p < 2) { ++o.truncated; break; }
        const uint32_t declared = (uint32_t(p[0]) << 8) | p[1];
        if (end - p < 2 + declared) { ++o.truncated; break; }
        const size_t L = itch::len_of(p[2]);
        if (L == 0 || L != declared) { ++o.errors; p += 2 + declared; continue; }
        if (!b->feed(p + 2, o.counts.data())) ++o.errors;
        p += 2 + declared;
      } else {
        const size_t L = itch::len_of(*p);
        if (L == 0) { ++o.errors; ++p; continue; }
        if (p + L > end) { ++o.truncated; break; }
        if (!b->feed(p, o.counts.data())) ++o.errors;
        p += L;
      }
      ++o.msgs;
    }
    o.ns = uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                        std::chrono::steady_clock::now() - t0).count());
    const uint64_t digest = b->digest();
    const size_t live = b->live();
    struct rusage ru;
    getrusage(RUSAGE_SELF, &ru);
    std::printf("{\"variant\":\"%s\",\"pass\":\"%s\",\"ns_per_msg\":%.2f,\"msgs\":%llu,"
                "\"digest\":\"%016llx\",\"live\":%zu,\"rss_max_kb\":%ld}\n",
                variant, pass == 0 ? "cold" : "warm",
                o.msgs ? double(o.ns) / double(o.msgs) : 0.0,
                (unsigned long long)o.msgs, (unsigned long long)digest, live, ru.ru_maxrss);
  }

  munmap(m, size);
  return 0;
}
