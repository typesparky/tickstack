// Differential fuzz for match::Engine: the generator emits a valid OUCH
// command stream and mirrors it into the naive reference matcher; the same
// bytes flow through the real codec + engine. Per command: Outcome equality
// (accept/reject, fills, canceled, rested), live-order count equality, and
// an outbound-codec round trip. Digest compare every kCheckDiv commands,
// full canonical compare every kCheckFull commands and at the end, plus an
// internal-consistency check (by_id_/FIFO/level aggregates) per command.
//
//   tick_fuzz_match [ops=1e6] [seed_hex=5EED] [dump_file|-]
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "gen_match.hpp"
#include "itch.hpp"
#include "match/engine.hpp"
#include "ouch.hpp"
#include "ref_match.hpp"

namespace {

constexpr uint64_t kCheckDiv = 251, kCheckFull = 4097;

bool fills_equal(const std::vector<match::Fill>& a, const std::vector<match::Fill>& b) {
  if (a.size() != b.size()) return false;
  for (size_t i = 0; i < a.size(); ++i) {
    if (a[i].ref != b[i].ref || a[i].shares != b[i].shares || a[i].price != b[i].price ||
        a[i].match_no != b[i].match_no)
      return false;
  }
  return true;
}

[[noreturn]] void dump_and_die(const match::Engine& b, const refm::Engine& rb, uint64_t op,
                               const char* what) {
  std::vector<uint64_t> ca, cb;
  b.canonical(ca);
  rb.canonical(cb);
  std::fprintf(stderr, "fuzz_match FAIL %s at op %llu (%zu vs %zu words)\n", what,
               (unsigned long long)op, ca.size(), cb.size());
  for (size_t k = 0; k < std::min(ca.size(), cb.size()); ++k) {
    if (ca[k] != cb[k]) {
      std::fprintf(stderr, "  first diff @ word %zu: engine %llu vs ref %llu\n", k,
                   (unsigned long long)ca[k], (unsigned long long)cb[k]);
      break;
    }
  }
  std::exit(1);
}

}  // namespace

int main(int argc, char** argv) {
  const uint64_t ops = argc > 1 ? std::strtoull(argv[1], nullptr, 10) : 1'000'000ULL;
  const uint64_t seed = argc > 2 ? std::strtoull(argv[2], nullptr, 16) : 0x5EEDULL;
  const char* dump = (argc > 3 && std::strcmp(argv[3], "-") != 0) ? argv[3] : nullptr;

  genm::Gen g(seed);
  refm::Engine rb;
  match::Engine b;
  std::vector<unsigned char> buf(genm::Gen::kMaxMsg);
  std::vector<uint64_t> ca, cb;
  FILE* df = dump ? std::fopen(dump, "wb") : nullptr;
  if (dump && !df) { std::fprintf(stderr, "cannot open %s\n", dump); return 2; }

  uint64_t checks = 0, full_checks = 0, fills_total = 0;
  const auto t0 = std::chrono::steady_clock::now();
  for (uint64_t i = 0; i < ops; ++i) {
    match::Outcome want;
    const size_t len = g.next(buf.data(), rb, want);
    if (df) std::fwrite(buf.data(), 1, len, df);

    const match::Outcome got = ouch::apply_command(b, buf.data(), len);
    if (got.accepted != want.accepted || got.reject != want.reject ||
        got.canceled != want.canceled || got.rested != want.rested ||
        !fills_equal(got.fills, want.fills)) {
      std::fprintf(stderr,
                   "fuzz_match FAIL at op %llu: got(accepted=%d reject=%u canceled=%u rested=%u fills=%zu)"
                   " want(accepted=%d reject=%u canceled=%u rested=%u fills=%zu)\n",
                   (unsigned long long)i, got.accepted, unsigned(got.reject), got.canceled,
                   got.rested, got.fills.size(), want.accepted, unsigned(want.reject),
                   want.canceled, want.rested, want.fills.size());
      return 1;
    }
    fills_total += got.fills.size();
    if (b.live() != rb.live()) {
      std::fprintf(stderr, "fuzz_match FAIL live mismatch at op %llu: engine %zu vs ref %zu\n",
                   (unsigned long long)i, b.live(), rb.live());
      return 1;
    }
    if ((i < 500 || i % kCheckDiv == 0 || i % kCheckFull == 0 || i + 1 == ops) && !b.internals_ok()) {
      std::fprintf(stderr, "fuzz_match FAIL internals at op %llu code %d\n", (unsigned long long)i, b.last_fail());
      return 1;
    }
    if (i % kCheckDiv == 0) {
      ++checks;
      if (b.digest() != rb.digest()) dump_and_die(b, rb, i, "digest mismatch");
    }
    if (i % kCheckFull == 0 || i + 1 == ops) {
      ++full_checks;
      b.canonical(ca);
      rb.canonical(cb);
      if (ca != cb) dump_and_die(b, rb, i, "canonical mismatch");
    }
  }
  const uint64_t ns = uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                   std::chrono::steady_clock::now() - t0).count());
  if (df) std::fclose(df);
  std::printf("fuzz_match PASS ops=%llu seed=%llx fills=%llu digest=%016llx checks=%llu full_checks=%llu ns=%llu ops_per_s=%.0f\n",
              (unsigned long long)ops, (unsigned long long)seed, (unsigned long long)fills_total,
              (unsigned long long)b.digest(), (unsigned long long)checks,
              (unsigned long long)full_checks, (unsigned long long)ns,
              double(ops) / (double(ns) / 1e9));
  return 0;
}
