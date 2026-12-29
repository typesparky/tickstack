#pragma once
// Deterministic OUCH command-flow generator for differential engine fuzzing.
//
// Emits valid command streams (every X/R references a live client order;
// shares never exceed the resting quantity) into the naive reference engine,
// which is ground truth for fills/rests — the real engine must reproduce the
// identical Outcomes from the bytes alone.
//
// Mix: passive adds (rest), marketable adds (cross at a resting price),
// partial cancels, full cancels, replaces (may cross).
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "ouch.hpp"
#include "ref_match.hpp"

namespace genm {

// xorshift128+ — same rng family as tests/gen.hpp.
struct Rng {
  uint64_t a, b;
  explicit Rng(uint64_t seed) : a(seed), b(seed ^ 0xD1B54A32D192ED03ULL) {
    for (int i = 0; i < 8; ++i) next();
  }
  uint64_t next() {
    uint64_t s1 = a, s0 = b;
    a = s0;
    s1 ^= s1 >> 17 ^ (s1 << 23);
    b = s1;
    return s1 + s0;
  }
  uint32_t below(uint32_t n) {
    if (n == 0) {
      std::fprintf(stderr, "BUG: below(0)\n");
      std::abort();
    }
    return uint32_t(next() % n);
  }
};

class Gen {
 public:
  static constexpr size_t kMaxMsg = 26;
  static constexpr size_t kCap = 4096;  // live-order ceiling

  explicit Gen(uint64_t seed) : rng_(seed) {}

  size_t next(unsigned char* buf, refm::Engine& rb, match::Outcome& out) {
    ++ops_;
    if (pool_.size() >= kCap) {
      const size_t len = emit_marketable(buf, rb, out);
      verify_pool(rb, out);
      return len;
    }
    const uint32_t r = rng_.below(100);
    size_t len;
    if (r < 35 || pool_.empty()) len = emit_passive_add(buf, rb, out);
    else if (r < 55) len = emit_marketable(buf, rb, out);
    else if (r < 70) len = emit_cancel_partial(buf, rb, out);
    else if (r < 85) len = emit_cancel_full(buf, rb, out);
    else len = emit_replace(buf, rb, out);
    verify_pool(rb, out);
    return len;
  }

 private:
  struct Live { uint64_t id, stock; uint8_t side; uint32_t shares; uint64_t price; };

  static uint64_t sym(uint32_t i) {
    static const char* names[4] = {"AAPL    ", "MSFT    ", "TSLA    ", "NVDA    "};
    uint64_t v; std::memcpy(&v, names[i], 8); return v;
  }
  uint64_t passive_price() { return 100000 + uint64_t(rng_.below(41)) * 100; }
  size_t pick() {
    if (pool_.empty()) {
      std::fprintf(stderr, "BUG: pick on empty pool\n");
      std::abort();
    }
    return rng_.below(uint32_t(pool_.size()));
  }

  void verify_pool(const refm::Engine& rb, const match::Outcome& out) {
    for (const Live& l : pool_) {
      if (!rb.has(l.id)) {
        std::fprintf(stderr, "BUG at op %llu: pool holds ref %llu (shares %u) missing from reference\n",
                     (unsigned long long)ops_, (unsigned long long)l.id, l.shares);
        std::fprintf(stderr, "last cmd: %s\n", last_desc_.c_str());
        std::fprintf(stderr, "last outcome: accepted=%d canceled=%u rested=%u fills=%zu\n",
                     out.accepted, out.canceled, out.rested, out.fills.size());
        for (const match::Fill& f : out.fills)
          std::fprintf(stderr, "  fill ref %llu sh %u px %llu match %llu\n",
                       (unsigned long long)f.ref, f.shares, (unsigned long long)f.price,
                       (unsigned long long)f.match_no);
        std::fprintf(stderr, "pool:");
        for (const Live& q : pool_) std::fprintf(stderr, " [id %llu sh %u]", (unsigned long long)q.id, q.shares);
        std::fprintf(stderr, "\n");
        std::vector<uint64_t> c;
        rb.canonical(c);
        std::fprintf(stderr, "rb canonical:");
        for (uint64_t w : c) std::fprintf(stderr, " %llu", (unsigned long long)w);
        std::fprintf(stderr, "\n");
        std::abort();
      }
    }
  }

  void sync(match::Outcome& out) {
    for (const match::Fill& f : out.fills) {
      bool hit = false;
      for (auto it = pool_.begin(); it != pool_.end(); ++it) {
        if (it->id == f.ref) {
          hit = true;
          if (f.shares > it->shares) {
            std::fprintf(stderr, "BUG: fill %u exceeds tracked shares %u for ref %llu\n",
                         f.shares, it->shares, (unsigned long long)f.ref);
            std::abort();
          }
          it->shares -= f.shares;
          if (it->shares == 0) pool_.erase(it);
          break;
        }
      }
      if (!hit) {
        std::fprintf(stderr, "BUG: fill for ref %llu not present in pool\n",
                     (unsigned long long)f.ref);
        std::abort();
      }
    }
  }

  size_t emit_passive_add(unsigned char* buf, refm::Engine& rb, match::Outcome& out) {
    ouch::EnterOrder m;
    m.ref = next_id_++;
    m.stock = sym(rng_.below(4));
    m.side = rng_.below(2) == 0 ? match::SIDE_BUY : match::SIDE_SELL;
    m.shares = rng_.below(1000) + 1;
    m.price = passive_price();
    out = rb.submit(m.stock, m.ref, m.side, m.shares, m.price);
    if (out.rested > 0) pool_.push_back(Live{m.ref, m.stock, m.side, out.rested, m.price});
    sync(out);  // a passive add priced through the book can cross resting orders
    ouch::encode_enter(buf, m);
    last_desc_ = "E ref=" + std::to_string(m.ref) + " sh=" + std::to_string(m.shares) +
                 " px=" + std::to_string(m.price);
    return 26;
  }

  size_t emit_marketable(unsigned char* buf, refm::Engine& rb, match::Outcome& out) {
    const size_t i = pick();
    const Live l = pool_[i];
    ouch::EnterOrder m;
    m.ref = next_id_++;
    m.stock = l.stock;
    m.side = l.side == match::SIDE_BUY ? match::SIDE_SELL : match::SIDE_BUY;
    m.shares = rng_.below(500) + 1;
    const int64_t through = static_cast<int64_t>(rng_.below(3)) - 1;
    const int64_t adj = through * 100;
    const int64_t raw = m.side == match::SIDE_BUY ? static_cast<int64_t>(l.price) + adj
                                                  : static_cast<int64_t>(l.price) - adj;
    m.price = static_cast<uint32_t>(raw);
    out = rb.submit(m.stock, m.ref, m.side, m.shares, m.price);
    if (out.rested > 0) pool_.push_back(Live{m.ref, m.stock, m.side, out.rested, m.price});
    sync(out);
    ouch::encode_enter(buf, m);
    last_desc_ = "E(mkt) ref=" + std::to_string(m.ref) + " sh=" + std::to_string(m.shares) +
                 " px=" + std::to_string(m.price) + " (vs resting id " + std::to_string(l.id) + ")";
    return 26;
  }

  size_t emit_cancel_partial(unsigned char* buf, refm::Engine& rb, match::Outcome& out) {
    const size_t i = pick();
    Live& l = pool_[i];
    const uint32_t n = rng_.below(l.shares) + 1;
    const uint64_t cancel_id = l.id;  // capture BEFORE swap-pop invalidates l
    out = rb.cancel(cancel_id, n);
    l.shares -= n;
    if (l.shares == 0) {
      pool_[i] = pool_.back();
      pool_.pop_back();
    }
    ouch::encode_cancel(buf, ouch::CancelOrder{cancel_id, n});
    last_desc_ = "X(partial) ref=" + std::to_string(cancel_id) + " sh=" + std::to_string(n);
    return 13;
  }

  size_t emit_cancel_full(unsigned char* buf, refm::Engine& rb, match::Outcome& out) {
    const size_t i = pick();
    const Live l = pool_[i];
    out = rb.cancel(l.id, 0xFFFFFFFFu);
    pool_[i] = pool_.back(); pool_.pop_back();
    ouch::encode_cancel(buf, ouch::CancelOrder{l.id, 0xFFFFFFFFu});
    last_desc_ = "X(full) ref=" + std::to_string(l.id) + " sh=" + std::to_string(l.shares);
    return 13;
  }

  size_t emit_replace(unsigned char* buf, refm::Engine& rb, match::Outcome& out) {
    const size_t i = pick();
    const Live l = pool_[i];
    const uint64_t nid = next_id_++;
    const uint32_t nsh = rng_.below(1000) + 1;
    const uint64_t np = passive_price();
    out = rb.replace(l.id, nid, nsh, np);
    pool_[i] = Live{nid, l.stock, l.side, out.rested, np};
    if (out.rested == 0) pool_.erase(pool_.begin() + static_cast<long>(i));
    sync(out);
    ouch::encode_replace(buf, ouch::ReplaceOrder{l.id, nid, nsh, static_cast<uint32_t>(np)});
    last_desc_ = "R orig=" + std::to_string(l.id) + " new=" + std::to_string(nid) +
                 " sh=" + std::to_string(nsh) + " px=" + std::to_string(np) +
                 " rested=" + std::to_string(out.rested) + " canceled=" + std::to_string(out.canceled);
    return 25;
  }

  Rng rng_;
  std::vector<Live> pool_;
  uint64_t next_id_ = 1;
  uint64_t ops_ = 0;
  std::string last_desc_;

 public:
  const std::string& last_desc() const { return last_desc_; }
  std::string pool_str() const {
    std::string t;
    for (const Live& q : pool_) t += " [id " + std::to_string(q.id) + " sh " + std::to_string(q.shares) + "]";
    return t;
  }

};

}  // namespace genm
