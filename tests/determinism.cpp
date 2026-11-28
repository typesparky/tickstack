// Event-sourcing determinism check: replay the same OUCH command log into
// fresh engines, once per pass; every pass must produce the identical state
// digest. Cross-process/cross-core equivalence is verified by running this
// binary multiple times (e.g. under taskset with different core masks) and
// diffing the printed digests.
//
//   tick_determinism <log> [passes=3] [max_cmds=all]
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include "match/engine.hpp"
#include "ouch.hpp"

int main(int argc, char** argv) {
  if (argc < 2) {
    std::fprintf(stderr, "usage: tick_determinism <log> [passes=3] [max_cmds]\n");
    return 2;
  }
  const char* path = argv[1];
  const int passes = argc > 2 ? std::atoi(argv[2]) : 3;
  const uint64_t max_cmds = argc > 3 ? std::strtoull(argv[3], nullptr, 10) : ~0ULL;

  int fd = open(path, O_RDONLY);
  if (fd < 0) { std::fprintf(stderr, "cannot open %s\n", path); return 2; }
  struct stat st;
  if (fstat(fd, &st) != 0) { std::fprintf(stderr, "cannot stat %s\n", path); return 2; }
  const size_t size = size_t(st.st_size);
  void* m = mmap(nullptr, size, PROT_READ, MAP_PRIVATE, fd, 0);
  close(fd);
  if (m == MAP_FAILED) { std::fprintf(stderr, "cannot mmap %s\n", path); return 2; }
  const unsigned char* base = static_cast<const unsigned char*>(m);

  std::vector<uint64_t> digests;
  std::vector<uint64_t> ns_per;
  uint64_t msgs0 = 0;
  for (int pass = 0; pass < passes; ++pass) {
    match::Engine e;
    const unsigned char* p = base;
    const unsigned char* end = base + size;
    uint64_t msgs = 0;
    const auto t0 = std::chrono::steady_clock::now();
    while (p < end && msgs < max_cmds) {
      const size_t L = ouch::len_in(*p);
      if (L == 0 || p + L > end) {
        std::fprintf(stderr, "malformed log at byte %td\n", p - base);
        return 1;
      }
      (void)ouch::apply_command(e, p, L);
      p += L;
      ++msgs;
    }
    const uint64_t ns = uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                     std::chrono::steady_clock::now() - t0).count());
    digests.push_back(e.digest());
    ns_per.push_back(ns);
    if (pass == 0) msgs0 = msgs;
    else if (msgs != msgs0) {
      std::fprintf(stderr, "determinism FAIL: pass %d consumed %llu cmds vs %llu\n",
                   pass, (unsigned long long)msgs, (unsigned long long)msgs0);
      return 1;
    }
  }

  for (int pass = 1; pass < passes; ++pass) {
    if (digests[pass] != digests[0]) {
      std::fprintf(stderr, "determinism FAIL: pass %d digest %016llx != pass 0 %016llx\n",
                   pass, (unsigned long long)digests[pass], (unsigned long long)digests[0]);
      return 1;
    }
  }
  std::printf("determinism PASS cmds=%llu passes=%d digest=%016llx ns_per_pass=[", 
              (unsigned long long)msgs0, passes, (unsigned long long)digests[0]);
  for (size_t i = 0; i < ns_per.size(); ++i)
    std::printf("%s%llu", i ? "," : "", (unsigned long long)ns_per[i]);
  std::printf("]\n");
  munmap(m, size);
  return 0;
}
