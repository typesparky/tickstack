#pragma once
// Incremental limit order book (L3 orders, aggregated levels).
// Single-writer; all state derived solely from the message stream, so replay
// is deterministic. Order storage is a slab + free list (stable indices, no
// per-order allocation). FIFO queues preserve priority semantics: a replace
// loses priority (remove + append).
//
// Research scaffolding: the two hot-path index structures are policies.
//   LevelIdx — per-side price→Level container (at_or_create on every add,
//              find on every execute/cancel/delete/replace).
//   RefIdx   — order-ref→slab-slot container (every E/X/C/D/U, ~54% of msgs).
// book::Book is the M1 baseline instantiation (std::map levels +
// unordered_map refs); alternative policies plug in via the same interface
// and must reproduce the pinned digests exactly (research/PLAN.md).
#include <cstdint>
#include <functional>
#include <map>
#include <unordered_map>
#include <vector>

#include "itch.hpp"

namespace book {

inline constexpr uint8_t SIDE_BUY = 0, SIDE_SELL = 1;

struct Level { uint64_t total = 0; uint32_t count = 0; int32_t head = -1, tail = -1; };

// ---- Level index policy: ordered std::map (M1 baseline) --------------------
struct StdLevelIdx {
  using Map = std::map<uint64_t, Level, std::greater<uint64_t>>;
  Map m;
  Level& at_or_create(uint64_t price) { return m[price]; }
  Level* find(uint64_t price) {
    const auto it = m.find(price);
    return it == m.end() ? nullptr : &it->second;
  }
  void erase(uint64_t price) { m.erase(price); }
  size_t size() const { return m.size(); }
  // ascending=false: price DESC (bids); true: price ASC (asks)
  template <class F>
  void for_each_sorted(bool ascending, F&& f) const {
    if (ascending) {
      for (auto it = m.rbegin(); it != m.rend(); ++it) f(it->first, it->second);
    } else {
      for (const auto& [price, lv] : m) f(price, lv);
    }
  }
};

// ---- Ref index policy: unordered_map (M1 baseline) -------------------------
struct UMapRefIdx {
  std::unordered_map<uint64_t, int32_t> m;
  bool contains(uint64_t ref) const { return m.find(ref) != m.end(); }
  void insert(uint64_t ref, int32_t slot) { m.emplace(ref, slot); }
  int32_t* find(uint64_t ref) {
    const auto it = m.find(ref);
    return it == m.end() ? nullptr : &it->second;
  }
  void erase(uint64_t ref) { m.erase(ref); }
};

template <class LevelIdx, class RefIdx>
class BookT {
 public:
  // All mutators return false on a stream violation (unknown ref, duplicate
  // ref, zero/oversized shares); callers count violations and decide policy.
  bool add(uint64_t stock, uint64_t ref, uint8_t side, uint32_t shares, uint64_t price) {
    if (shares == 0 || refs_.contains(ref)) return false;
    const uint32_t si = intern(stock);
    const int32_t oi = alloc();
    Order& o = orders_[oi];
    o = {ref, price, shares, si, side, -1, -1};
    Level& lv = syms_[si].side(side).at_or_create(price);
    o.prev = lv.tail; o.next = -1;
    if (lv.tail >= 0) orders_[lv.tail].next = oi; else lv.head = oi;
    lv.tail = oi;
    lv.total += shares; ++lv.count;
    refs_.insert(ref, oi);
    ++live_;
    return true;
  }

  bool execute(uint64_t ref, uint32_t shares) { return reduce(ref, shares); }

  bool cancel(uint64_t ref, uint32_t shares) { return reduce(ref, shares); }

  bool remove(uint64_t ref) {
    const int32_t* slot = refs_.find(ref);
    if (!slot) return false;
    return reduce(ref, orders_[*slot].shares);
  }

  bool replace(uint64_t orig, uint64_t ref, uint32_t shares, uint64_t price) {
    const int32_t* slot = refs_.find(orig);
    if (!slot) return false;
    const Order& o = orders_[*slot];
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
      emit_side(out, s.bid, /*ascending=*/false);
      emit_side(out, s.ask, /*ascending=*/true);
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
    LevelIdx bid;
    LevelIdx ask;
    LevelIdx& side(uint8_t s) { return s == SIDE_BUY ? bid : ask; }
  };

  void emit_side(std::vector<uint64_t>& out, const LevelIdx& m, bool ascending) const {
    out.push_back(m.size());
    m.for_each_sorted(ascending, [&](uint64_t price, const Level& lv) {
      out.push_back(price); out.push_back(lv.total); out.push_back(lv.count);
      for (int32_t i = lv.head; i >= 0; i = orders_[i].next) {
        out.push_back(orders_[i].id); out.push_back(orders_[i].shares);
      }
    });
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

  bool reduce(uint64_t ref, uint32_t shares) {
    int32_t* slot = refs_.find(ref);
    if (!slot || shares == 0 || shares > orders_[*slot].shares) return false;
    const int32_t oi = *slot;
    Order& o = orders_[oi];
    LevelIdx& idx = syms_[o.sym].side(o.side);
    Level* lv = idx.find(o.price);
    if (!lv) return false;  // unreachable if invariants hold
    o.shares -= shares;
    lv->total -= shares;
    if (o.shares == 0) {
      if (o.prev >= 0) orders_[o.prev].next = o.next; else lv->head = o.next;
      if (o.next >= 0) orders_[o.next].prev = o.prev; else lv->tail = o.prev;
      if (--lv->count == 0) idx.erase(o.price);
      refs_.erase(ref);
      free_.push_back(oi);
      --live_;
    }
    return true;
  }

  std::vector<Order> orders_;
  std::vector<int32_t> free_;
  RefIdx refs_;
  std::map<uint64_t, uint32_t> sym_ids_;  // ordered; see research PLAN H5
  std::vector<Sym> syms_;
  size_t live_ = 0;
};

// M1 baseline instantiation.
using Book = BookT<StdLevelIdx, UMapRefIdx>;

}  // namespace book
