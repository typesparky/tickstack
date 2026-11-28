#pragma once
// Symbol-sharded deterministic matching engine group (M2.5).
//
// Sharding invariant: every command for a symbol routes to the same shard
// (stock key * phi -> shard), and orders only ever cross within their own
// symbol — so a shard's per-symbol state is IDENTICAL to a single-engine
// run on the same log. The sharded fuzzer proves it via per-stock digest
// maps between the sharded group and a single-engine run.
//
// Ref->shard routing mirrors what a real gateway keeps: inserted on
// accepted Enter/Replace-new, never expired (a stale mapping still routes
// to the right shard; the shard's engine answers authoritatively).
#include <cstdint>
#include <map>
#include <unordered_map>
#include <vector>

#include "ouch.hpp"

namespace match {

inline size_t route_stock(uint64_t stock, size_t n_shards) {
  return static_cast<size_t>(((stock * 0x9E3779B97F4A7C15ULL) >> 32) % n_shards);
}

// Per-stock digest map from any engine-like type with a compatible
// canonical() (single EngineT, or a ShardGroup whose shards are walked
// individually). Used as the equality oracle between configurations.
// Appends per-stock digests to `out` (does NOT clear it — callers clear
// once, then shard groups append per shard).
template <class E>
void compute_stock_digests(const E& e, std::map<uint64_t, uint64_t>& out) {
  std::vector<uint64_t> c;
  e.canonical(c);
  if (c.size() < 2) return;
  size_t i = 2;  // skip per-instance cmds / match_no counters
  while (i < c.size()) {
    const uint64_t key = c[i++];
    const size_t start = i;
    const uint64_t nb = c[i++];
    for (uint64_t k = 0; k < nb; ++k) i += 3 + 2 * c[i + 2];
    const uint64_t na = c[i++];
    for (uint64_t k = 0; k < na; ++k) i += 3 + 2 * c[i + 2];
    uint64_t h = 1469598103934665603ULL;
    for (size_t q = start; q < i; ++q) { h ^= c[q]; h *= 1099511628211ULL; }
    out[key] = h;
  }
}

template <class EngineT>
class ShardGroup {
 public:
  explicit ShardGroup(size_t n_shards) : shards_(n_shards) {}

  size_t shard_count() const { return shards_.size(); }
  static size_t route_stock(uint64_t stock, size_t n_shards) {
    return static_cast<size_t>(((stock * 0x9E3779B97F4A7C15ULL) >> 32) % n_shards);
  }
  size_t route_stock(uint64_t stock) const { return route_stock(stock, shards_.size()); }

  Outcome apply(const unsigned char* p, size_t len) {
    if (len == 0) return rejected(Reject::BAD_COMMAND);
    switch (p[0]) {
      case 'E': {
        if (len != 26) return rejected(Reject::BAD_COMMAND);
        const auto m = ouch::decode_enter(p);
        const size_t s = route_stock(m.stock, shards_.size());
        Outcome o = shards_[s].submit(m.stock, m.ref, m.side, m.shares, m.price);
        if (o.accepted) ref_shard_[m.ref] = s;
        return o;
      }
      case 'X': {
        if (len != 13) return rejected(Reject::BAD_COMMAND);
        const auto m = ouch::decode_cancel(p);
        const auto it = ref_shard_.find(m.ref);
        if (it == ref_shard_.end()) return rejected(Reject::UNKNOWN_REF);
        return shards_[it->second].cancel(m.ref, m.shares);
      }
      case 'R': {
        if (len != 25) return rejected(Reject::BAD_COMMAND);
        const auto m = ouch::decode_replace(p);
        const auto it = ref_shard_.find(m.orig);
        if (it == ref_shard_.end()) return rejected(Reject::UNKNOWN_REF);
        const size_t s = it->second;
        Outcome o = shards_[s].replace(m.orig, m.ref, m.shares, m.price);
        if (o.accepted) ref_shard_[m.ref] = s;  // new leg rests on the same shard
        return o;
      }
      default:
        return rejected(Reject::BAD_COMMAND);
    }
  }

  const EngineT& shard(size_t i) const { return shards_[i]; }
  size_t live() const {
    size_t n = 0;
    for (const auto& s : shards_) n += s.live();
    return n;
  }

  // Per-stock digest map — the equality oracle between the sharded group
  // and a single-engine run (per-stock state must be identical).
  void stock_digests(std::map<uint64_t, uint64_t>& out) const {
    out.clear();
    for (const auto& s : shards_) compute_stock_digests(s, out);
  }

 private:
  std::vector<EngineT> shards_;
  std::unordered_map<uint64_t, size_t> ref_shard_;
};

}  // namespace match
