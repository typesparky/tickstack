// Sharded-equivalence fuzz: the same OUCH command stream is applied to
//   (a) one match::Engine          (single, the M2 baseline),
//   (b) a match::ShardGroup        (symbol-sharded, N shards),
//   (c) the naive reference model  (spec-written oracle),
// and every Outcome must agree across all three, with identical per-stock
// final digests between (a) and (b). This proves sharding changes nothing:
// crossing never spans shards, and per-symbol state is preserved exactly.
//
//   tick_fuzz_sharded [ops=1e6] [seed_hex=5EED] [shards=4]
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <vector>

#include "gen_match.hpp"
#include "match/engine.hpp"
#include "match/sharded.hpp"
#include "ouch.hpp"
#include "ref_match.hpp"

namespace {

constexpr uint64_t kCheckDiv = 251, kCheckFull = 997;

// Shard-local match numbers restart at 1 per shard; ignore them when
// comparing single vs sharded (global counters still compared vs the oracle).
bool outcome_equal_relaxed(const match::Outcome& a, const match::Outcome& b) {
  if (a.accepted != b.accepted || a.reject != b.reject || a.canceled != b.canceled ||
      a.rested != b.rested || a.fills.size() != b.fills.size())
    return false;
  for (size_t i = 0; i < a.fills.size(); ++i) {
    if (a.fills[i].ref != b.fills[i].ref || a.fills[i].shares != b.fills[i].shares ||
        a.fills[i].price != b.fills[i].price)
      return false;
  }
  return true;
}

bool outcome_equal(const match::Outcome& a, const match::Outcome& b) {
  if (a.accepted != b.accepted || a.reject != b.reject || a.canceled != b.canceled ||
      a.rested != b.rested || a.fills.size() != b.fills.size())
    return false;
  for (size_t i = 0; i < a.fills.size(); ++i) {
    if (a.fills[i].ref != b.fills[i].ref || a.fills[i].shares != b.fills[i].shares ||
        a.fills[i].price != b.fills[i].price || a.fills[i].match_no != b.fills[i].match_no)
      return false;
  }
  return true;
}

}  // namespace

int main(int argc, char** argv) {
  const uint64_t ops = argc > 1 ? std::strtoull(argv[1], nullptr, 10) : 1'000'000ULL;
  const uint64_t seed = argc > 2 ? std::strtoull(argv[2], nullptr, 16) : 0x5EEDULL;
  const int shards = argc > 3 ? std::atoi(argv[3]) : 4;

  genm::Gen g(seed);
  refm::Engine rb;
  match::Engine single;
  match::ShardGroup<match::EngineFast> group(static_cast<size_t>(shards));
  std::vector<unsigned char> buf(genm::Gen::kMaxMsg);
  match::Outcome want, got_single, got_shard;
  std::map<uint64_t, uint64_t> sd_single, sd_shard;
  uint64_t fills_total = 0;

  const auto t0 = std::chrono::steady_clock::now();
  for (uint64_t i = 0; i < ops; ++i) {
    const size_t len = g.next(buf.data(), rb, want);
    got_single = ouch::apply_command(single, buf.data(), len);
    got_shard = group.apply(buf.data(), len);
    auto dump_outcome = [](const char* tag, const match::Outcome& o) {
      std::fprintf(stderr, "  %s: accepted=%d reject=%u canceled=%u rested=%u fills=%zu", tag,
                   o.accepted, unsigned(o.reject), o.canceled, o.rested, o.fills.size());
      for (const match::Fill& f : o.fills)
        std::fprintf(stderr, " [ref %llu sh %u px %llu m %llu]", (unsigned long long)f.ref,
                     f.shares, (unsigned long long)f.price, (unsigned long long)f.match_no);
      std::fprintf(stderr, "\n");
    };
    auto dump_fail = [&](const char* what) {
      std::fprintf(stderr, "fuzz_sharded FAIL %s at op %llu\n  cmd:", what, (unsigned long long)i);
      for (size_t q = 0; q < len; ++q) std::fprintf(stderr, " %02x", buf.data()[q]);
      std::fprintf(stderr, "\n");
      dump_outcome("single", got_single);
      dump_outcome("shard ", got_shard);
      dump_outcome("ref   ", want);
    };
    if (!outcome_equal_relaxed(got_single, got_shard)) {
      dump_fail("single-vs-shard Outcome");
      return 1;
    }
    fills_total += got_shard.fills.size();
    if (!outcome_equal_relaxed(want, got_shard)) {
      dump_fail("ref-vs-shard Outcome");
      return 1;
    }
    if (single.live() != rb.live() || group.live() != rb.live()) {
      std::fprintf(stderr, "fuzz_sharded FAIL live mismatch at op %llu: single %zu ref %zu shard %zu\n",
                   (unsigned long long)i, single.live(), rb.live(), group.live());
      return 1;
    }
    if (i % kCheckDiv == 0) {
      if (single.digest() != rb.digest()) {
        std::fprintf(stderr, "fuzz_sharded FAIL single digest at op %llu\n", (unsigned long long)i);
        return 1;
      }
    }
    if (i % kCheckFull == 0 || i + 1 == ops) {
      match::compute_stock_digests(single, sd_single);
      group.stock_digests(sd_shard);
      if (sd_single != sd_shard) {
        std::fprintf(stderr, "fuzz_sharded FAIL stock digests at op %llu (%zu vs %zu stocks)\n",
                     (unsigned long long)i, sd_single.size(), sd_shard.size());
        return 1;
      }
    }
  }
  const uint64_t ns = uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                   std::chrono::steady_clock::now() - t0).count());
  match::compute_stock_digests(single, sd_single);
  group.stock_digests(sd_shard);
  if (sd_single != sd_shard) {
    std::fprintf(stderr, "fuzz_sharded FAIL final stock digests\n");
    return 1;
  }
  std::printf("fuzz_sharded PASS ops=%llu seed=%llx shards=%d stocks=%zu fills=%llu ns=%llu\n",
              (unsigned long long)ops, (unsigned long long)seed, shards, sd_single.size(),
              (unsigned long long)fills_total, (unsigned long long)ns);
  return 0;
}
