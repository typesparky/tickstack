#pragma once
// Ref-index policies shared by the M1 book and the M2 matching engine.
// Interface: contains(ref), insert(ref, slot), find(ref) -> int32_t* | null,
// erase(ref), size(). Slot is an int32 slab index owned by the caller.
//
// - UMapRefIdx   : std::unordered_map (the M1/M2 baseline).
// - OpenRefMixIdx: open addressing, linear probing, multiplicative key mix.
//   M1 research finding (H2/H2b): Nasdaq order refs are sequential, and
//   identity-mapped keys cluster catastrophically in power-of-two linear
//   probing (2.26x slower); mixing with the golden-ratio multiplier scatters
//   them (+26% net). Backward-shift deletion keeps chains tombstone-free.
//   Refs are nonzero, so key 0 marks an empty slot.
#include <cstdint>
#include <unordered_map>
#include <vector>

namespace idx {

struct UMapRefIdx {
  std::unordered_map<uint64_t, int32_t> m;
  bool contains(uint64_t ref) const { return m.find(ref) != m.end(); }
  void insert(uint64_t ref, int32_t slot) { m.emplace(ref, slot); }
  int32_t* find(uint64_t ref) {
    const auto it = m.find(ref);
    return it == m.end() ? nullptr : &it->second;
  }
  const int32_t* find(uint64_t ref) const {
    const auto it = m.find(ref);
    return it == m.end() ? nullptr : &it->second;
  }
  void erase(uint64_t ref) { m.erase(ref); }
  size_t size() const { return m.size(); }
  template <class F> void for_each(F&& f) const {
    for (const auto& [id, slot] : m) f(id, slot);
  }
};

struct OpenRefMixIdx {
  std::vector<uint64_t> keys_;
  std::vector<int32_t> vals_;
  size_t bits_ = 16;
  size_t count_ = 0;
  static constexpr uint64_t kMul = 0x9E3779B97F4A7C15ULL;

  size_t cap() const { return size_t(1) << bits_; }
  size_t home(uint64_t ref) const {
    return static_cast<size_t>((ref * kMul) >> (64 - bits_));
  }

  OpenRefMixIdx() { rehash(16); }

  void rehash(size_t bits) {
    std::vector<uint64_t> ok = std::move(keys_);
    std::vector<int32_t> ov = std::move(vals_);
    bits_ = bits;
    count_ = 0;
    keys_.assign(cap(), 0);
    vals_.assign(cap(), -1);
    for (size_t i = 0; i < ok.size(); ++i)
      if (ok[i] != 0) insert_raw(ok[i], ov[i]);
  }

  void insert_raw(uint64_t ref, int32_t slot) {
    size_t i = home(ref);
    while (keys_[i] != 0) i = (i + 1) & (cap() - 1);
    keys_[i] = ref;
    vals_[i] = slot;
    ++count_;
  }

  int32_t* find(uint64_t ref) {
    size_t i = home(ref);
    while (keys_[i] != 0) {
      if (keys_[i] == ref) return &vals_[i];
      i = (i + 1) & (cap() - 1);
    }
    return nullptr;
  }
  const int32_t* find(uint64_t ref) const {
    return const_cast<OpenRefMixIdx*>(this)->find(ref);
  }

  bool contains(uint64_t ref) const { return find(ref) != nullptr; }

  void insert(uint64_t ref, int32_t slot) {
    if ((count_ + 1) * 10 >= cap() * 7) rehash(bits_ + 1);
    insert_raw(ref, slot);
  }

  void erase(uint64_t ref) {  // backward-shift deletion
    size_t i = home(ref);
    while (keys_[i] != ref) {
      if (keys_[i] == 0) return;  // absent (invariant violation; ignore)
      i = (i + 1) & (cap() - 1);
    }
    keys_[i] = 0;
    --count_;
    const size_t mask = cap() - 1;
    size_t j = (i + 1) & mask;
    while (keys_[j] != 0) {
      const size_t h = home(keys_[j]);
      const bool move = (i < j) ? (h <= i || h > j) : (h <= i && h > j);
      if (move) {
        keys_[i] = keys_[j];
        vals_[i] = vals_[j];
        keys_[j] = 0;
        i = j;
      }
      j = (j + 1) & mask;
    }
  }

  size_t size() const { return count_; }
  template <class F> void for_each(F&& f) const {
    for (size_t i = 0; i < keys_.size(); ++i)
      if (keys_[i] != 0) f(keys_[i], vals_[i]);
  }
};

}  // namespace idx
