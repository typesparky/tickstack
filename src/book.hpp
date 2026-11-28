#pragma once
// Incremental limit order book (L3 orders, aggregated levels).
// Single-writer; all state derived solely from the message stream, so replay
// is deterministic. Order storage is a slab + free list (stable indices, no
// per-order allocation). Levels live in one map type per side (comparator
// std::greater); bids iterate forward (price DESC), asks in reverse (ASC).
// Intrusive FIFO queues preserve priority semantics: a replace loses priority
// (remove + append).
#include <cstdint>
#include <map>
#include <unordered_map>
#include <vector>

#include "itch.hpp"

namespace book {

inline constexpr uint8_t SIDE_BUY = 0, SIDE_SELL = 1;

struct Level { uint64_t total = 0; uint32_t count = 0; int32_t head = -1, tail = -1; };
using LevelMap = std::map<uint64_t, Level, std::greater<uint64_t>>;

class Book {
 public:
  // All mutators return false on a stream violation (unknown ref, duplicate
  // ref, zero/oversized shares); callers count violations and decide policy.
  bool add(uint64_t stock, uint64_t ref, uint8_t side, uint32_t shares, uint64_t price) {
    if (shares == 0 || by_ref_.count(ref)) return false;
    const uint32_t si = intern(stock);
    const int32_t oi = alloc();
    Order& o = orders_[oi];
    o = {ref, price, shares, si, side, -1, -1};
    push(syms_[si].side_map(side), price, oi);
    by_ref_.emplace(ref, oi);
    ++live_;
    return true;
  }

  bool execute(uint64_t ref, uint32_t shares) { return reduce(ref, shares); }

  bool cancel(uint64_t ref, uint32_t shares) { return reduce(ref, shares); }

  bool remove(uint64_t ref) {
    const auto it = by_ref_.find(ref);
    if (it == by_ref_.end()) return false;
    return reduce(ref, orders_[it->second].shares);
  }

  bool replace(uint64_t orig, uint64_t ref, uint32_t shares, uint64_t price) {
    const auto it = by_ref_.find(orig);
    if (it == by_ref_.end()) return false;
    const Order& o = orders_[it->second];
    const uint64_t stock = syms_[o.sym].key;
    const uint8_t side = o.side;
    if (!remove(orig)) return false;
    return add(stock, ref, side, shares, price);
  }

  size_t live() const { return live_; }
  size_t symbol_count() const { return sym_ids_.size(); }

  // Canonical linearization (the single source of truth for differential
  // testing and top-of-book extraction):
  //   per symbol (key ascending): [key, n_bid_levels,
  //     per bid level (price DESC): price, total, count, then FIFO (id, shares)...],
  //   [n_ask_levels, per ask level (price ASC): same fields]
  void canonical(std::vector<uint64_t>& out) const {
    out.clear();
    for (const auto& [key, idx] : sym_ids_) {
      const Sym& s = syms_[idx];
      out.push_back(key);
      emit_side(out, s.bid, /*ascending=*/false);  // greater map forward = price DESC
      emit_side(out, s.ask, /*ascending=*/true);   // reverse iteration    = price ASC
    }
  }

  uint64_t digest() const {
    std::vector<uint64_t> c;
    canonical(c);
    uint64_t h = 1469598103934665603ULL;
    for (uint64_t w : c) { h ^= w; h *= 1099511628211ULL; }
    return h;
  }

 private:
  struct Order { uint64_t id, price, shares; uint32_t sym; uint8_t side; int32_t prev, next; };
  struct Sym {
    uint64_t key;
    LevelMap bid;  // price DESC on forward iteration
    LevelMap ask;  // price ASC on reverse iteration
    LevelMap& side_map(uint8_t side) { return side == SIDE_BUY ? bid : ask; }
  };

  void emit_side(std::vector<uint64_t>& out, const LevelMap& m, bool ascending) const {
    out.push_back(m.size());
    if (ascending) {
      for (auto it = m.rbegin(); it != m.rend(); ++it) emit_level(out, it->first, it->second);
    } else {
      for (const auto& [price, lv] : m) emit_level(out, price, lv);
    }
  }

  void emit_level(std::vector<uint64_t>& out, uint64_t price, const Level& lv) const {
    out.push_back(price); out.push_back(lv.total); out.push_back(lv.count);
    for (int32_t i = lv.head; i >= 0; i = orders_[i].next) {
      out.push_back(orders_[i].id); out.push_back(orders_[i].shares);
    }
  }

  uint32_t intern(uint64_t key) {
    auto [it, inserted] = sym_ids_.emplace(key, uint32_t(syms_.size()));
    if (inserted) syms_.push_back(Sym{key, {}, {}});
    return it->second;
  }

  int32_t alloc() {
    if (!free_.empty()) { const int32_t i = free_.back(); free_.pop_back(); return i; }
    orders_.push_back({});
    return int32_t(orders_.size() - 1);
  }

  void push(LevelMap& m, uint64_t price, int32_t oi) {
    Level& lv = m[price];
    Order& o = orders_[oi];
    o.prev = lv.tail; o.next = -1;
    if (lv.tail >= 0) orders_[lv.tail].next = oi; else lv.head = oi;
    lv.tail = oi;
    lv.total += o.shares; ++lv.count;
  }

  void unlink(LevelMap& m, uint64_t price, int32_t oi) {
    Level& lv = m.at(price);
    Order& o = orders_[oi];
    if (o.prev >= 0) orders_[o.prev].next = o.next; else lv.head = o.next;
    if (o.next >= 0) orders_[o.next].prev = o.prev; else lv.tail = o.prev;
  }

  bool reduce(uint64_t ref, uint32_t shares) {
    const auto it = by_ref_.find(ref);
    if (it == by_ref_.end() || shares == 0 || shares > orders_[it->second].shares) return false;
    const int32_t oi = it->second;
    Order& o = orders_[oi];
    Sym& s = syms_[o.sym];
    LevelMap& m = s.side_map(o.side);
    const auto lit = m.find(o.price);
    if (lit == m.end()) return false;  // unreachable if invariants hold
    o.shares -= shares;
    lit->second.total -= shares;
    if (o.shares == 0) {
      unlink(m, o.price, oi);
      if (--lit->second.count == 0) m.erase(lit);
      by_ref_.erase(it);
      free_.push_back(oi);
      --live_;
    }
    return true;
  }

  std::vector<Order> orders_;
  std::vector<int32_t> free_;
  std::unordered_map<uint64_t, int32_t> by_ref_;
  std::map<uint64_t, uint32_t> sym_ids_;
  std::vector<Sym> syms_;
  size_t live_ = 0;
};

}  // namespace book
