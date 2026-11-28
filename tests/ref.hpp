#pragma once
// Naive, obviously-correct reference book used ONLY for differential testing.
// Optimized for clarity, not speed: orders in a std::map by id, per-level FIFO
// id vectors maintained by linear scan. Semantics mirror book::Book exactly:
//  - partial execute/cancel reduces shares in place (priority kept)
//  - full execute/cancel/delete removes the order
//  - empty levels disappear (real book erases them; must match)
//  - replace = remove + append (priority lost, matches Nasdaq)
//  - 'C' execution price is informational: shares reduce at the stored level
#include <cstdint>
#include <map>
#include <set>
#include <vector>

namespace ref {

inline constexpr uint8_t SIDE_BUY = 0, SIDE_SELL = 1;

class Book {
 public:
  bool add(uint64_t stock, uint64_t id, uint8_t side, uint32_t shares, uint64_t price) {
    if (shares == 0 || by_id_.count(id)) return false;
    seen_.insert(stock);
    by_id_[id] = O{stock, side, shares, price};
    levels_[stock][side][price].push_back(id);
    return true;
  }

  bool execute(uint64_t id, uint32_t shares) { return reduce(id, shares); }
  bool cancel(uint64_t id, uint32_t shares) { return reduce(id, shares); }

  bool remove(uint64_t id) {
    const auto it = by_id_.find(id);
    if (it == by_id_.end()) return false;
    return reduce(id, it->second.shares);
  }

  bool replace(uint64_t orig, uint64_t id, uint32_t shares, uint64_t price) {
    const auto it = by_id_.find(orig);
    if (it == by_id_.end()) return false;
    const O o = it->second;
    if (!remove(orig)) return false;
    return add(o.stock, id, o.side, shares, price);
  }

  size_t live() const { return by_id_.size(); }

  // Same layout as book::Book::canonical():
  // per symbol (key ascending): key, n_bid_levels, [price,total,count,(id,shares)...]...,
  // n_ask_levels, [same, price ASC]...
  void canonical(std::vector<uint64_t>& out) const {
    out.clear();
    for (uint64_t stock : seen_) {
      out.push_back(stock);
      const auto sit = levels_.find(stock);
      for (int side = SIDE_BUY; side <= SIDE_SELL; ++side) {
        if (sit == levels_.end()) { out.push_back(0); continue; }
        const auto dit = sit->second.find(uint8_t(side));
        if (dit == sit->second.end() || dit->second.empty()) { out.push_back(0); continue; }
        const auto& m = dit->second;  // price ascending
        out.push_back(m.size());
        if (side == SIDE_BUY) {
          for (auto it = m.rbegin(); it != m.rend(); ++it) emit_level(out, it->first, it->second);
        } else {
          for (const auto& [price, ids] : m) emit_level(out, price, ids);
        }
      }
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
  struct O { uint64_t stock; uint8_t side; uint32_t shares; uint64_t price; };

  void emit_level(std::vector<uint64_t>& out, uint64_t price, const std::vector<uint64_t>& ids) const {
    uint64_t total = 0;
    for (uint64_t id : ids) total += by_id_.at(id).shares;
    out.push_back(price);
    out.push_back(total);
    out.push_back(ids.size());
    for (uint64_t id : ids) {
      out.push_back(id);
      out.push_back(by_id_.at(id).shares);
    }
  }

  bool reduce(uint64_t id, uint32_t shares) {
    const auto it = by_id_.find(id);
    if (it == by_id_.end() || shares == 0 || shares > it->second.shares) return false;
    O& o = it->second;
    o.shares -= shares;
    if (o.shares == 0) {
      auto& ids = levels_.at(o.stock).at(o.side).at(o.price);
      for (size_t i = 0; i < ids.size(); ++i)
        if (ids[i] == id) { ids.erase(ids.begin() + long(i)); break; }
      if (ids.empty()) levels_.at(o.stock).at(o.side).erase(o.price);
      by_id_.erase(it);
    }
    return true;
  }

  std::map<uint64_t, O> by_id_;
  std::set<uint64_t> seen_;
  // stock -> side -> price -> FIFO ids (price ascending; bids iterated reversed)
  std::map<uint64_t, std::map<uint8_t, std::map<uint64_t, std::vector<uint64_t>>>> levels_;
};

}  // namespace ref
