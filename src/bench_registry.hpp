#pragma once
// Variant registry for the book-structure research bench.
//
// IBook is the measurement interface: a virtual feed() call per message adds
// a small constant cost, but it is IDENTICAL for every variant (including the
// map_uum control), so A/B ratios stay fair. Absolute ns/msg is slightly
// inflated for all variants equally — documented in research/PLAN.md.
// canonical() is exposed so tick_fuzz can differentially verify ANY variant
// against the naive reference model, not just the default book.
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "apply.hpp"
#include "book.hpp"

namespace bench {

struct IBook {
  virtual ~IBook() = default;
  virtual bool feed(const unsigned char* p, uint64_t* counts) = 0;
  virtual uint64_t digest() const = 0;
  virtual size_t live() const = 0;
  virtual void canonical(std::vector<uint64_t>& out) const = 0;
};

template <class B>
struct Adapter final : IBook {
  B b;
  bool feed(const unsigned char* p, uint64_t* counts) override {
    return apply_msg(b, p, counts);
  }
  uint64_t digest() const override { return b.digest(); }
  size_t live() const override { return b.live(); }
  void canonical(std::vector<uint64_t>& out) const override { b.canonical(out); }
};

using Factory = std::function<std::unique_ptr<IBook>()>;

inline std::unordered_map<std::string, Factory>& registry() {
  static std::unordered_map<std::string, Factory> r;
  return r;
}
inline const std::vector<std::string>& order() {
  static std::vector<std::string> o;
  return o;
}
inline bool reg(const std::string& name, Factory f) {
  registry()[name] = std::move(f);
  const_cast<std::vector<std::string>&>(order()).push_back(name);
  return true;
}
inline Factory find(const std::string& name) {
  const auto it = registry().find(name);
  return it == registry().end() ? nullptr : it->second;
}

// ---- Variants -------------------------------------------------------------

// map_uum: baseline policies (std::map levels + unordered_map refs).
// This is also the CONTROL variant for every A/B comparison.
inline const bool _reg_map_uum =
    reg("map_uum", [] { return std::unique_ptr<IBook>(new Adapter<book::Book>()); });

// openrefmix (H2b, KEPT): open addressing with multiplicative key mixing.
inline const bool _reg_openrefmix =
    reg("openrefmix", [] {
      return std::unique_ptr<IBook>(new Adapter<book::BookT<book::StdLevelIdx, book::OpenRefMixIdx>>());
    });

// hashlvl (H3, KEPT): mixed-hash level index; refs still unordered_map.
inline const bool _reg_hashlvl =
    reg("hashlvl", [] {
      return std::unique_ptr<IBook>(new Adapter<book::BookT<book::HashLevelIdx, book::UMapRefIdx>>());
    });

// best_pair (H6, KEPT): HashLevelIdx + OpenRefMixIdx composed. + H4 packing.
inline const bool _reg_best_pair =
    reg("best_pair", [] {
      return std::unique_ptr<IBook>(new Adapter<book::BookT<book::HashLevelIdx, book::OpenRefMixIdx>>());
    });

}  // namespace bench
