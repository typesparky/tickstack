// Differential fuzz: the generator emits a valid ITCH stream and mirrors it
// into the naive reference book; the same bytes flow through the real
// codec + book (any registered variant). Digest compare every kCheckDiv ops,
// full canonical compare every kCheckFull ops and at the end. Divergence
// exits 1 with the first differing canonical word and context.
//
//   tick_fuzz [ops=1e7] [seed_hex=5EED] [dump_file|-] [variant=map_uum]
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <vector>

#include "bench_registry.hpp"
#include "gen.hpp"
#include "ref.hpp"

namespace {

constexpr uint64_t kCheckDiv = 251, kCheckFull = 4096;

[[noreturn]] void diverge(const char* what, uint64_t op, bench::IBook& b, const ref::Book& rb) {
  std::vector<uint64_t> ca, cb;
  b.canonical(ca);
  rb.canonical(cb);
  char hb[24], hr[24];
  std::snprintf(hb, sizeof hb, "%016llx", (unsigned long long)b.digest());
  std::snprintf(hr, sizeof hr, "%016llx", (unsigned long long)rb.digest());
  std::fprintf(stderr, "fuzz FAIL %s at op %llu: book %s vs ref %s (%zu vs %zu words)\n",
               what, (unsigned long long)op, hb, hr, ca.size(), cb.size());
  const size_t n = std::min(ca.size(), cb.size());
  for (size_t i = 0; i < n; ++i) {
    if (ca[i] != cb[i]) {
      std::fprintf(stderr, "first diff @ word %zu: book %llu vs ref %llu\n",
                   i, (unsigned long long)ca[i], (unsigned long long)cb[i]);
      for (size_t j = i > 4 ? i - 4 : 0, e = std::min(n, i + 4); j < e; ++j)
        std::fprintf(stderr, "  [%zu] %llu | %llu%s\n", j,
                     (unsigned long long)ca[j], (unsigned long long)cb[j], j == i ? "  <-- first diff" : "");
      break;
    }
  }
  std::exit(1);
}

}  // namespace

int main(int argc, char** argv) {
  const uint64_t ops = argc > 1 ? std::strtoull(argv[1], nullptr, 10) : 10'000'000ULL;
  const uint64_t seed = argc > 2 ? std::strtoull(argv[2], nullptr, 16) : 0x5EEDULL;
  const char* dump = (argc > 3 && std::strcmp(argv[3], "-") != 0) ? argv[3] : nullptr;
  const char* variant = argc > 4 ? argv[4] : "map_uum";

  const bench::Factory make = bench::find(variant);
  if (!make) {
    std::fprintf(stderr, "unknown variant %s (registered:", variant);
    for (const std::string& n : bench::order()) std::fprintf(stderr, " %s", n.c_str());
    std::fprintf(stderr, ")\n");
    return 2;
  }

  gen::Gen g(seed);
  ref::Book rb;
  std::unique_ptr<bench::IBook> bp = make();
  bench::IBook& b = *bp;
  std::vector<unsigned char> buf(gen::Gen::kMaxMsg);
  std::vector<uint64_t> ca, cb;
  FILE* df = dump ? std::fopen(dump, "wb") : nullptr;
  if (dump && !df) { std::fprintf(stderr, "cannot open %s\n", dump); return 2; }

  uint64_t checks = 0, full_checks = 0;
  const auto t0 = std::chrono::steady_clock::now();
  for (uint64_t i = 0; i < ops; ++i) {
    const size_t len = g.next(buf.data(), rb);
    if (df) std::fwrite(buf.data(), 1, len, df);
    if (!b.feed(buf.data(), nullptr)) diverge("feed rejected valid op", i, b, rb);
    if (b.live() != rb.live()) diverge("live-order count mismatch", i, b, rb);
    if (i % kCheckDiv == 0) {
      ++checks;
      if (b.digest() != rb.digest()) diverge("digest mismatch", i, b, rb);
    }
    if (i % kCheckFull == 0 || i + 1 == ops) {
      ++full_checks;
      b.canonical(ca);
      rb.canonical(cb);
      if (ca != cb) diverge("canonical mismatch", i, b, rb);
    }
  }
  const uint64_t ns = uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                   std::chrono::steady_clock::now() - t0).count());
  if (df) std::fclose(df);
  std::printf("fuzz PASS variant=%s ops=%llu seed=%llx digest=%016llx checks=%llu full_checks=%llu ns=%llu ops_per_s=%.0f\n",
              variant, (unsigned long long)ops, (unsigned long long)seed,
              (unsigned long long)b.digest(), (unsigned long long)checks,
              (unsigned long long)full_checks, (unsigned long long)ns,
              double(ops) / (double(ns) / 1e9));
  return 0;
}
