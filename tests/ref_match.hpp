#pragma once
// Naive reference matching engine — differential oracle for match::Engine.
//
// Structurally simpler than the engine (std::map per side keyed by price,
// std::deque FIFO per level, no slab), but with identical semantics:
//   - submit crosses best-first at the resting price, remainder rests at the
//     FIFO tail
//   - partial cancel keeps priority; full cancel/removal on zero shares
//   - replace is atomic: new leg validated before the original is canceled;
//     the new leg loses priority and may cross immediately
//   - a limit only crosses levels its price actually beats (price lock)
// Kept deliberately free of the engine's slab tricks so bugs cannot be
// shared — the deque/vector allocations ARE the oracle's cost, accepted.
#include <cstdint>
#include <deque>
#include <map>
#include <set>
#include <vector>

#include "match/engine.hpp"

namespace refm {

inline constexpr uint8_t SIDE_BUY = 0, SIDE_SELL = 1;

class Engine {
 public:
  match::Outcome submit(uint64_t stock, uint64_t ref, uint8_t side, uint32_t shares, uint64_t price) {
    if (shares == 0) return match::rejected(match::Reject::ZERO_SHARES);
    if (by_id_.count(ref)) return match::rejected(match::Reject::DUPLICATE_REF);
    seen_.insert(stock);
    match::Outcome out;
    cross_and_rest(stock, ref, side, shares, price, out);
    ++cmds_;
    return out;
  }

  match::Outcome cancel(uint64_t ref, uint32_t shares = 0xFFFFFFFFu) {
    const auto it = by_id_.find(ref);
    if (it == by_id_.end()) return match::rejected(match::Reject::UNKNOWN_REF);
    const uint32_t n = std::min(shares, it->second.shares);
    if (n == 0) return match::rejected(match::Reject::ZERO_SHARES);
    match::Outcome out;
    out.canceled = n;
    auto& side_map = levels_[it->second.stock][it->second.side];
    auto& q = side_map[it->second.price];
    it->second.shares -= n;
    if (it->second.shares == 0) {
      q.erase(std::remove(q.begin(), q.end(), ref), q.end());
      if (q.empty()) side_map.erase(it->second.price);  // empty level husks must go
      by_id_.erase(it);
    }
    ++cmds_;
    return out;
  }

  match::Outcome replace(uint64_t orig, uint64_t ref, uint32_t shares, uint64_t price) {
    if (shares == 0) return match::rejected(match::Reject::ZERO_SHARES);
    if (by_id_.count(ref)) return match::rejected(match::Reject::DUPLICATE_REF);
    const auto it = by_id_.find(orig);
    if (it == by_id_.end()) return match::rejected(match::Reject::UNKNOWN_REF);
    const O saved = it->second;
    // cancel orig
    auto& q = levels_[saved.stock][saved.side][saved.price];
    q.erase(std::remove(q.begin(), q.end(), orig), q.end());
    by_id_.erase(it);
    match::Outcome out;
    out.canceled = saved.shares;
    seen_.insert(saved.stock);
    cross_and_rest(saved.stock, ref, saved.side, shares, price, out);
    ++cmds_;
    return out;
  }

  size_t live() const { return by_id_.size(); }
  bool has(uint64_t id) const { return by_id_.count(id) != 0; }

  // Same layout as match::Engine::canonical().
  void canonical(std::vector<uint64_t>& out) const {
    out.clear();
    out.push_back(cmds_);
    out.push_back(match_no_);
    for (uint64_t stock : seen_) {
      out.push_back(stock);
      const auto sit = levels_.find(stock);
      for (int side = SIDE_BUY; side <= SIDE_SELL; ++side) {
        if (sit == levels_.end()) { out.push_back(0); continue; }
        const auto dit = sit->second.find(uint8_t(side));
        if (dit == sit->second.end()) { out.push_back(0); continue; }
        const auto& m = dit->second;  // price ascending
        uint64_t live_levels = 0;
        for (const auto& [price, q] : m)
          if (!q.empty()) ++live_levels;
        out.push_back(live_levels);
        if (side == SIDE_BUY) {
          for (auto it = m.rbegin(); it != m.rend(); ++it)
            if (!it->second.empty()) emit_level(out, it->first, it->second);
        } else {
          for (const auto& [price, q] : m)
            if (!q.empty()) emit_level(out, price, q);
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
  struct O { uint64_t id, price; uint32_t shares; uint64_t stock; uint8_t side; };

  void cross_and_rest(uint64_t stock, uint64_t ref, uint8_t side, uint32_t shares,
                      uint64_t price, match::Outcome& out) {
    uint32_t remaining = shares;
    const uint8_t opp = side == SIDE_BUY ? SIDE_SELL : SIDE_BUY;
    auto& opp_levels = levels_[stock][opp];
    while (remaining > 0 && !opp_levels.empty()) {
      // bids: best = highest price (rbegin); asks: best = lowest (begin)
      auto lit = opp == SIDE_BUY ? std::prev(opp_levels.end()) : opp_levels.begin();
      const uint64_t best_price = lit->first;
      const bool crosses = side == SIDE_BUY ? price >= best_price : price <= best_price;
      if (!crosses) break;
      auto& q = lit->second;
      while (remaining > 0 && !q.empty()) {
        const uint64_t rid = q.front();
        O& o = by_id_.at(rid);
        const uint32_t fill = std::min(remaining, o.shares);
        remaining -= fill;
        o.shares -= fill;
        out.fills.push_back(match::Fill{rid, fill, best_price, ++match_no_});
        if (o.shares == 0) {
          q.pop_front();
          by_id_.erase(rid);
        }
      }
      if (q.empty()) opp_levels.erase(lit);
    }
    if (remaining > 0) {
      levels_[stock][side][price].push_back(ref);
      by_id_[ref] = O{ref, price, remaining, stock, side};
      out.rested = remaining;
    }
  }

  void emit_level(std::vector<uint64_t>& out, uint64_t price, const std::deque<uint64_t>& q) const {
    out.push_back(price);
    uint64_t total = 0;
    for (uint64_t id : q) total += by_id_.at(id).shares;
    out.push_back(total);
    out.push_back(q.size());
    for (uint64_t id : q) {
      out.push_back(id);
      out.push_back(by_id_.at(id).shares);
    }
  }

  std::map<uint64_t, O> by_id_;
  std::set<uint64_t> seen_;
  // stock -> side -> price -> FIFO ids (price ascending; bids iterated reversed)
  std::map<uint64_t, std::map<uint8_t, std::map<uint64_t, std::deque<uint64_t>>>> levels_;
  uint64_t cmds_ = 0;
  uint64_t match_no_ = 0;
};

}  // namespace refm
