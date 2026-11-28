#pragma once
// Deterministic limit-order matching engine (M2/M2.5).
//
// - Single-writer, event-sourced: state is a pure function of the command
//   log. No wall clock anywhere in the path — replays reproduce digests.
// - Semantics:
//     * submit: crosses the opposite side best-first, FIFO within a level,
//       at the RESTING order's price, with a PRICE LOCK (a limit only
//       crosses levels it actually beats); any remainder rests at its own
//       price, appended to the FIFO tail (replace loses priority, may cross).
//     * cancel(ref, shares): partial keeps priority; full removes.
//     * replace(orig, new_ref, shares, price): atomic — the new leg is
//       validated before the original is touched.
// - Fill prices are always the resting level's price. Match numbers ascend.
// - Ref-index is a policy (idx::UMapRefIdx baseline / idx::OpenRefMixIdx
//   fast). The ORDER slab is packed to 32 bytes (sym u16, cap 65,536
//   symbols — the real feed uses 8,841; guarded at submit).
//
// Level index stays an ordered map on purpose: unlike the market-data book
// (which only needs best price at canonical time), crossing needs best-first
// ordered access per fill round. A hash level index without an ordered
// ladder would make crossing O(levels). The ladder/skip-list experiment is
// future work; the ref-index and slab wins from M1 transfer directly.
#include <algorithm>
#include <cstdio>
#include <cstdint>
#include <map>
#include <vector>

#include "refidx.hpp"

namespace match {

inline constexpr uint8_t SIDE_BUY = 0, SIDE_SELL = 1;

enum class Reject : uint8_t {
  NONE = 0,
  DUPLICATE_REF = 1,
  UNKNOWN_REF = 2,
  ZERO_SHARES = 3,
  BAD_COMMAND = 4,
  CAP_EXCEEDED = 5,
};

struct Fill {
  uint64_t ref;
  uint32_t shares;
  uint64_t price;
  uint64_t match_no;
};

struct Outcome {
  bool accepted = true;
  Reject reject = Reject::NONE;
  std::vector<Fill> fills;
  uint32_t canceled = 0;
  uint32_t rested = 0;
};

inline Outcome rejected(Reject r) {
  Outcome o;
  o.accepted = false;
  o.reject = r;
  return o;
}

struct Level { uint64_t total = 0; uint32_t count = 0; int32_t head = -1, tail = -1; };
using LevelMap = std::map<uint64_t, Level, std::greater<uint64_t>>;

template <class RefIdx>
class EngineT {
 public:
  Outcome submit(uint64_t stock, uint64_t ref, uint8_t side, uint32_t shares, uint64_t price) {
    if (shares == 0) return rejected(Reject::ZERO_SHARES);
    if (refs_.contains(ref)) return rejected(Reject::DUPLICATE_REF);
    const uint32_t si = intern(stock);
    if (si > 0xFFFF) return rejected(Reject::CAP_EXCEEDED);  // packed Order: sym u16
    Outcome out;
    const int32_t oi = alloc();
    Order& o = orders_[oi];
    o = {ref, price, shares, static_cast<uint16_t>(si), side, 0, -1, -1};
    refs_.insert(ref, oi);
    cross_and_rest(si, side, ref, oi, shares, price, out);
    ++cmds_;
    return out;
  }

  Outcome cancel(uint64_t ref, uint32_t shares = 0xFFFFFFFFu) {
    int32_t* slot = refs_.find(ref);
    if (!slot) return rejected(Reject::UNKNOWN_REF);
    const uint32_t n = std::min(shares, orders_[*slot].shares);
    if (n == 0) return rejected(Reject::ZERO_SHARES);
    Outcome out;
    reduce(*slot, ref, n);
    out.canceled = n;
    ++cmds_;
    return out;
  }

  Outcome replace(uint64_t orig, uint64_t ref, uint32_t shares, uint64_t price) {
    // Validate the new leg BEFORE touching the original (atomic replace).
    if (shares == 0) return rejected(Reject::ZERO_SHARES);
    if (refs_.contains(ref)) return rejected(Reject::DUPLICATE_REF);
    int32_t* slot = refs_.find(orig);
    if (!slot) return rejected(Reject::UNKNOWN_REF);
    const int32_t oi = *slot;
    const uint64_t stock = syms_[orders_[oi].sym].key;
    const uint8_t side = orders_[oi].side;
    const uint16_t sym16 = orders_[oi].sym;
    LevelMap& m = syms_[orders_[oi].sym].side(orders_[oi].side);
    const auto lit = m.find(orders_[oi].price);
    if (lit == m.end()) return rejected(Reject::UNKNOWN_REF);  // unreachable
    const uint32_t orig_shares = orders_[oi].shares;
    // cancel orig
    lit->second.total -= orig_shares;
    unlink(&lit->second, oi);
    if (--lit->second.count == 0) m.erase(orders_[oi].price);
    refs_.erase(orig);
    free_.push_back(oi);
    Outcome out;
    out.canceled = orig_shares;
    // fresh leg (slot may be the recycled oi — capture fields first)
    const int32_t ni = alloc();
    Order& n = orders_[ni];
    n = {ref, price, shares, sym16, side, 0, -1, -1};
    refs_.insert(ref, ni);
    cross_and_rest(sym16, side, ref, ni, shares, price, out);
    ++cmds_;
    return out;
  }

  size_t live() const { return refs_.size(); }
  size_t symbol_count() const { return sym_ids_.size(); }
  bool has_ref(uint64_t ref) const { return refs_.contains(ref); }
  uint64_t commands() const { return cmds_; }

  // Canonical state: [cmds, match_no, per symbol (key ascending): key,
  //  n_bid_levels, per bid level (price DESC): price, total, count,
  //  FIFO (id, shares)..., n_ask_levels, (price ASC): same fields]
  void canonical(std::vector<uint64_t>& out) const {
    out.clear();
    out.push_back(cmds_);
    out.push_back(match_no_);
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

  // Debug invariant check: by_id_ <-> FIFO consistency, level aggregates,
  // free-list hygiene. Canonical cannot see by_id_ ghosts; this can.
  bool internals_ok() const {
    fail_ = 0;
    std::vector<char> in_fifo(orders_.size(), 0);
    for (const auto& [key, idx] : sym_ids_) {
      const Sym& s = syms_[idx];
      for (const LevelMap* m : {&s.bid, &s.ask}) {
        for (const auto& [price, lv] : *m) {
          uint64_t total = 0;
          uint32_t count = 0;
          for (int32_t i = lv.head; i >= 0; ) {
            const Order& o = orders_[i];
            if (in_fifo[i]) { fail_ = 1; return false; }
            in_fifo[i] = 1;
            total += o.shares;
            ++count;
            if (!refs_.contains(o.id)) { fail_ = 2; return false; }
            i = o.next;
          }
          if (total != lv.total || count != lv.count) {
            fail_ = 3;
            std::fprintf(stderr, "drift: sym key %llu price %llu lv.total %llu actual %llu lv.count %u actual %u\n",
                         (unsigned long long)key, (unsigned long long)price,
                         (unsigned long long)lv.total, (unsigned long long)total, lv.count, count);
            return false;
          }
          if (lv.tail >= 0 && orders_[lv.tail].next != -1) { fail_ = 4; return false; }
        }
      }
    }
    refs_.for_each([&](uint64_t id, int32_t slot) {
      if (slot < 0 || static_cast<size_t>(slot) >= orders_.size()) { fail_ = 5; return; }
      if (orders_[slot].id != id) { fail_ = 5; return; }
      if (!in_fifo[slot]) { fail_ = 6; return; }
    });
    if (fail_) return false;
    for (int32_t f : free_) {
      if (f >= 0 && static_cast<size_t>(f) < orders_.size() && in_fifo[f]) { fail_ = 7; return false; }
    }
    return true;
  }

  int last_fail() const { return fail_; }

 private:
  struct Order { uint64_t id, price; uint32_t shares; uint16_t sym; uint8_t side; uint8_t pad_; int32_t prev, next; };
  struct Sym {
    uint64_t key;
    LevelMap bid;
    LevelMap ask;
    LevelMap& side(uint8_t s) { return s == SIDE_BUY ? bid : ask; }
  };

  static uint8_t other(uint8_t side) { return side == SIDE_BUY ? SIDE_SELL : SIDE_BUY; }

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

  // Cross the fresh order (slot oi, already in by_id_) against the opposite
  // side best-first with a price lock, then rest its remainder at its own
  // price. On a full cross the slot is released (it never joined a FIFO).
  void cross_and_rest(uint32_t si, uint8_t side, uint64_t ref, int32_t oi,
                      uint32_t shares, uint64_t price, Outcome& out) {
    Order& o = orders_[oi];
    uint32_t remaining = shares;
    LevelMap& opp = syms_[si].side(other(side));
    const bool crossing_asks = side == SIDE_BUY;
    while (remaining > 0 && !opp.empty()) {
      auto lit = crossing_asks ? std::prev(opp.end()) : opp.begin();
      // Price lock: a limit only crosses levels it actually beats.
      const uint64_t best_price = lit->first;
      if (crossing_asks ? price < best_price : price > best_price) break;
      Level& lv = lit->second;
      while (remaining > 0 && lv.head >= 0) {
        const int32_t ri = lv.head;
        Order& r = orders_[ri];
        const uint32_t fill = std::min(remaining, r.shares);
        remaining -= fill;
        r.shares -= fill;
        lv.total -= fill;
        out.fills.push_back(Fill{r.id, fill, r.price, ++match_no_});
        if (r.shares == 0) {
          lv.head = r.next;
          if (lv.head >= 0) orders_[lv.head].prev = -1; else lv.tail = -1;
          --lv.count;
          refs_.erase(r.id);
          free_.push_back(ri);
        }
      }
      if (lv.count == 0) opp.erase(lit);
    }

    if (remaining > 0) {
      o.shares = remaining;  // write back the remainder (slot held full size)
      Level& lv = syms_[si].side(side)[price];
      o.prev = lv.tail; o.next = -1;
      if (lv.tail >= 0) orders_[lv.tail].next = oi; else lv.head = oi;
      lv.tail = oi;
      lv.total += remaining; ++lv.count;
      out.rested = remaining;
    } else {
      refs_.erase(ref);       // fully crossed: never entered a FIFO
      free_.push_back(oi);
    }
  }

  void reduce(int32_t oi, uint64_t ref, uint32_t shares) {
    Order& o = orders_[oi];
    o.shares -= shares;
    LevelMap& m = syms_[o.sym].side(o.side);
    const auto lit = m.find(o.price);
    if (lit == m.end()) return;  // unreachable if invariants hold
    Level& lv = lit->second;
    lv.total -= shares;
    if (o.shares == 0) {
      unlink(&lv, oi);
      if (--lv.count == 0) m.erase(o.price);
      refs_.erase(ref);
      free_.push_back(oi);
    }
  }

  void unlink(Level* lv, int32_t oi) {
    Order& o = orders_[oi];
    if (o.prev >= 0) orders_[o.prev].next = o.next; else lv->head = o.next;
    if (o.next >= 0) orders_[o.next].prev = o.prev; else lv->tail = o.prev;
  }

  std::vector<Order> orders_;
  std::vector<int32_t> free_;
  RefIdx refs_;
  std::map<uint64_t, uint32_t> sym_ids_;
  std::vector<Sym> syms_;
  uint64_t match_no_ = 0;
  uint64_t cmds_ = 0;
  mutable bool ok_ = true;
  mutable int fail_ = 0;
};

// M2 baseline (wire-compat alias) and the M2.5 fast instantiation.
using Engine = EngineT<idx::UMapRefIdx>;
using EngineFast = EngineT<idx::OpenRefMixIdx>;

}  // namespace match
