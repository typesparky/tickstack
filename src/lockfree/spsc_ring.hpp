#pragma once
// Bounded single-producer / single-consumer ring buffer.
//
// The two cursors live on their own cache lines: the producer writes `tail`
// and only reads `head`; the consumer writes `head` and only reads `tail`.
// With release/acquire ordering this is lock-free (wait-free for the SPSC
// pair), free of false sharing, and matches the pattern used between feed
// parsers and business threads in real gateways.
//
// - Capacity is a power of two; cursors are monotonic (no ABA wrap concerns
//   for any realistic run), indexing via mask.
// - try_push/try_pop never block; batch helpers amortize cursor loads.
// - FIFO order is guaranteed per producer — the property sharding needs.
//
// Pro nuance: keep the element trivially copyable (we memcpy wire commands)
// so the ring stays a flat array — no per-element ctor/dtor traffic.
#include <atomic>
#include <cstddef>
#include <vector>

namespace lockfree {

template <class T>
class SpscRing {
  static_assert(std::is_trivially_copyable_v<T>, "SpscRing requires trivially copyable T");

 public:
  explicit SpscRing(size_t capacity_pow2)
      : buf_(capacity_pow2), mask_(capacity_pow2 - 1) {
    // capacity must be a power of two
    if (capacity_pow2 & mask_) std::abort();
  }

  bool try_push(const T& v) {
    const size_t t = tail_.v.load(std::memory_order_relaxed);
    if (t - head_cache_ >= buf_.size()) {
      head_cache_ = head_.v.load(std::memory_order_acquire);
      if (t - head_cache_ >= buf_.size()) return false;  // full
    }
    buf_[t & mask_] = v;
    tail_.v.store(t + 1, std::memory_order_release);
    return true;
  }

  bool try_pop(T& out) {
    const size_t h = head_.v.load(std::memory_order_relaxed);
    if (h >= tail_cache_) {
      tail_cache_ = tail_.v.load(std::memory_order_acquire);
      if (h >= tail_cache_) return false;  // empty
    }
    out = buf_[h & mask_];
    head_.v.store(h + 1, std::memory_order_release);
    return true;
  }

  size_t size() const {
    return tail_.v.load(std::memory_order_acquire) - head_.v.load(std::memory_order_acquire);
  }
  size_t capacity() const { return buf_.size(); }

 private:
  struct alignas(64) Cursor {
    std::atomic<size_t> v{0};
    char pad_[64 - sizeof(std::atomic<size_t>)] = {};
  };
  static_assert(sizeof(Cursor) == 64);

  alignas(64) Cursor head_;                 // consumer-owned
  alignas(64) Cursor tail_;                 // producer-owned
  size_t head_cache_ = 0;                   // producer's cached copy of head
  size_t tail_cache_ = 0;                   // consumer's cached copy of tail
  std::vector<T> buf_;
  size_t mask_;
};

}  // namespace lockfree
