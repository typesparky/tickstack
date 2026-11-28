#pragma once
// Single dispatch point: parse one ITCH message and apply it to any book-like
// type (real book::Book and the fuzz driver's state share this path).
// Returns false on structural violation (unknown type, bad ref/shares).
#include <cstdint>

#include "book.hpp"
#include "itch.hpp"

template <class B>
inline bool apply_msg(B& b, const unsigned char* p, uint64_t* counts = nullptr) {
  const unsigned char t = p[0];
  const size_t L = itch::len_of(t);
  if (L == 0) return false;
  if (counts) counts[t]++;
  switch (t) {
    case 'A':
    case 'F': {  // MPID tail ignored for book purposes
      auto m = itch::parse_add(p);
      return b.add(m.stock, m.ref,
                   m.side == 'B' ? book::SIDE_BUY : book::SIDE_SELL,
                   m.shares, m.price);
    }
    case 'E': {
      auto m = itch::parse_exec(p);
      return b.execute(m.ref, m.shares);
    }
    case 'C': {  // execution price is informational; resting level unchanged
      auto m = itch::parse_exec_price(p);
      return b.execute(m.ref, m.shares);
    }
    case 'X': {
      auto m = itch::parse_cancel(p);
      return b.cancel(m.ref, m.shares);
    }
    case 'D': {
      auto m = itch::parse_delete(p);
      return b.remove(m.ref);
    }
    case 'U': {
      auto m = itch::parse_replace(p);
      return b.replace(m.orig, m.new_ref, m.shares, m.price);
    }
    default:
      return true;  // valid but not book-affecting (S R H Y L V W K J h P Q B I N)
  }
}
