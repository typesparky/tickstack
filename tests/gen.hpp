#pragma once
// Deterministic ITCH 5.0 stream generator for differential fuzzing.
// Emits valid, self-consistent messages (every E/X/D/U references a live
// order, shares never exceed the resting quantity) and mirrors the identical
// semantic op into the reference book — the generator's pool IS ground truth
// for what the real book must reproduce from the bytes alone.
//
// NOTE: the stock field is 8 raw bytes, NOT a BE integer — it must be
// memcpy'd onto the wire so itch::sym8()'s memcpy round-trips it unchanged.
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

#include "ref.hpp"

namespace gen {

// xorshift128+ — deterministic per seed, fast, sufficient for fuzzing.
struct Rng {
  uint64_t a, b;
  explicit Rng(uint64_t seed) : a(seed), b(seed ^ 0xD1B54A32D192ED03ULL) {
    for (int i = 0; i < 8; ++i) next();
  }
  uint64_t next() {
    uint64_t s1 = a, s0 = b;
    a = s0;
    s1 ^= s1 << 23;
    s1 ^= s1 >> 17;
    s1 ^= s0 ^ (s0 >> 26);
    b = s1;
    return s1 + s0;
  }
  uint32_t below(uint32_t n) { return uint32_t(next() % n); }
};

inline void w32(unsigned char* p, uint32_t v) {
  p[0] = static_cast<unsigned char>(v >> 24); p[1] = static_cast<unsigned char>(v >> 16);
  p[2] = static_cast<unsigned char>(v >> 8);  p[3] = static_cast<unsigned char>(v);
}
inline void w48(unsigned char* p, uint64_t v) {
  for (int i = 0; i < 6; ++i) p[i] = static_cast<unsigned char>(v >> (40 - 8 * i));
}
inline void w64(unsigned char* p, uint64_t v) {
  for (int i = 0; i < 8; ++i) p[i] = static_cast<unsigned char>(v >> (56 - 8 * i));
}
inline void w_sym(unsigned char* p, uint64_t key) { std::memcpy(p, &key, 8); }

class Gen {
 public:
  static constexpr size_t kMaxMsg = 44;
  static constexpr size_t kCap = 1024;  // live-order ceiling: keeps O(live) checks cheap

  explicit Gen(uint64_t seed) : rng_(seed) {}

  // Emits one message into buf and applies the same op to rb. Returns length.
  size_t next(unsigned char* buf, ref::Book& rb) {
    if (pool_.size() >= kCap) return emit_delete(buf, rb);
    const uint32_t r = rng_.below(100);
    if (r < 40 || pool_.empty()) return emit_add(buf, rb);
    if (r < 55) return emit_exec(buf, rb);
    if (r < 65) return emit_cancel(buf, rb);
    if (r < 78) return emit_delete(buf, rb);
    if (r < 90) return emit_replace(buf, rb);
    return emit_noise(buf);
  }

 private:
  struct Live { uint64_t id, stock; uint8_t side; uint32_t shares; };

  static uint64_t sym(uint32_t i) {
    static const char* names[4] = {"AAPL    ", "MSFT    ", "TSLA    ", "NVDA    "};
    uint64_t v; std::memcpy(&v, names[i], 8); return v;
  }
  uint64_t price() { return 100000 + uint64_t(rng_.below(41)) * 100; }
  size_t pick() { return rng_.below(uint32_t(pool_.size())); }

  size_t emit_add(unsigned char* buf, ref::Book& rb) {
    Live l;
    l.id = next_id_++;
    l.stock = sym(rng_.below(4));
    l.side = rng_.below(2) == 0 ? ref::SIDE_BUY : ref::SIDE_SELL;
    l.shares = rng_.below(1000) + 1;
    const uint64_t p = price();
    rb.add(l.stock, l.id, l.side, l.shares, p);
    std::memset(buf, 0, 36);
    buf[0] = 'A';
    w48(buf + 5, rng_.next());
    w64(buf + 11, l.id);
    buf[19] = l.side == ref::SIDE_BUY ? 'B' : 'S';
    w32(buf + 20, l.shares);
    w_sym(buf + 24, l.stock);
    w32(buf + 32, static_cast<uint32_t>(p));
    pool_.push_back(l);
    return 36;
  }

  size_t emit_exec(unsigned char* buf, ref::Book& rb) {
    const size_t i = pick();
    Live& l = pool_[i];
    const uint32_t n = rng_.below(l.shares) + 1;
    rb.execute(l.id, n);
    std::memset(buf, 0, 31);
    buf[0] = 'E';
    w48(buf + 5, rng_.next());
    w64(buf + 11, l.id);
    w32(buf + 19, n);
    w64(buf + 23, next_id_++);  // match number: unique, book-irrelevant
    l.shares -= n;
    if (l.shares == 0) { pool_[i] = pool_.back(); pool_.pop_back(); }
    return 31;
  }

  size_t emit_cancel(unsigned char* buf, ref::Book& rb) {
    const size_t i = pick();
    Live& l = pool_[i];
    const uint32_t n = rng_.below(l.shares) + 1;
    rb.cancel(l.id, n);
    std::memset(buf, 0, 23);
    buf[0] = 'X';
    w48(buf + 5, rng_.next());
    w64(buf + 11, l.id);
    w32(buf + 19, n);
    l.shares -= n;
    if (l.shares == 0) { pool_[i] = pool_.back(); pool_.pop_back(); }
    return 23;
  }

  size_t emit_delete(unsigned char* buf, ref::Book& rb) {
    const size_t i = pick();
    const Live l = pool_[i];
    rb.remove(l.id);
    std::memset(buf, 0, 19);
    buf[0] = 'D';
    w48(buf + 5, rng_.next());
    w64(buf + 11, l.id);
    pool_[i] = pool_.back(); pool_.pop_back();
    return 19;
  }

  size_t emit_replace(unsigned char* buf, ref::Book& rb) {
    const size_t i = pick();
    const Live l = pool_[i];
    const uint64_t nid = next_id_++;
    const uint32_t nsh = rng_.below(1000) + 1;
    const uint64_t np = price();
    rb.replace(l.id, nid, nsh, np);
    std::memset(buf, 0, 35);
    buf[0] = 'U';
    w48(buf + 5, rng_.next());
    w64(buf + 11, l.id);
    w64(buf + 19, nid);
    w32(buf + 27, nsh);
    w32(buf + 31, static_cast<uint32_t>(np));
    pool_[i] = Live{nid, l.stock, l.side, nsh};
    return 35;
  }

  size_t emit_noise(unsigned char* buf) {  // book-irrelevant, exercises dispatch
    if (rng_.below(2) == 0) {
      std::memset(buf, 0, 12);
      buf[0] = 'S';
      w48(buf + 5, rng_.next());
      buf[11] = 'T';
      return 12;
    }
    std::memset(buf, 0, 44);
    buf[0] = 'P';
    w48(buf + 5, rng_.next());
    w64(buf + 11, next_id_++);
    buf[19] = rng_.below(2) == 0 ? 'B' : 'S';
    w32(buf + 20, rng_.below(1000) + 1);
    w_sym(buf + 24, sym(rng_.below(4)));
    w32(buf + 32, static_cast<uint32_t>(price()));
    w64(buf + 36, next_id_++);
    return 44;
  }

  Rng rng_;
  std::vector<Live> pool_;
  uint64_t next_id_ = 1;
};

}  // namespace gen
