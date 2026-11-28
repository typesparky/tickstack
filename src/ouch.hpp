#pragma once
// OUCH-like wire codec for the matching engine (M2).
//
// All integers big-endian, same discipline as the ITCH codec. Two families:
//
// inbound (client -> engine), itch::len_of-style total lengths:
//   'E' EnterOrder   : type(1) ref(8) stock(8) side(1) shares(4) price(4) = 26
//   'X' CancelOrder  : type(1) ref(8) shares(4)                           = 13
//                      (shares 0xFFFFFFFF = cancel all)
//   'R' ReplaceOrder : type(1) orig(8) ref(8) shares(4) price(4)        = 25
//
// outbound (engine -> client):
//   'A' Accepted     : type(1) ref(8) rested(4)                           = 13
//   'J' Rejected     : type(1) ref(8) reason(1)                           = 10
//   'F' Executed     : type(1) ref(8) shares(4) price(4) match(8)         = 25
//   'C' Canceled     : type(1) ref(8) shares(4)                           = 13
//
// Side encoding matches the book: 'B' = buy, 'S' = sell.
#include <cstdint>
#include <cstring>

#include "itch.hpp"
#include "match/engine.hpp"

namespace ouch {

inline constexpr uint8_t len_in(unsigned char t) {
  switch (t) {
    case 'E': return 26;
    case 'X': return 13;
    case 'R': return 25;
    default: return 0;
  }
}
inline constexpr uint8_t len_out(unsigned char t) {
  switch (t) {
    case 'A': return 13;
    case 'J': return 10;
    case 'F': return 25;
    case 'C': return 13;
    default: return 0;
  }
}

inline void w8(unsigned char* p, uint8_t v) { p[0] = v; }
inline void w32(unsigned char* p, uint32_t v) {
  p[0] = static_cast<unsigned char>(v >> 24); p[1] = static_cast<unsigned char>(v >> 16);
  p[2] = static_cast<unsigned char>(v >> 8);  p[3] = static_cast<unsigned char>(v);
}
inline void w64(unsigned char* p, uint64_t v) {
  for (int i = 0; i < 8; ++i) p[i] = static_cast<unsigned char>(v >> (56 - 8 * i));
}

// ---- inbound decode --------------------------------------------------------

struct EnterOrder { uint64_t ref, stock; uint8_t side; uint32_t shares, price; };
struct CancelOrder { uint64_t ref; uint32_t shares; };
struct ReplaceOrder { uint64_t orig, ref; uint32_t shares, price; };

inline uint8_t side_char(uint8_t side) { return side == match::SIDE_BUY ? 'B' : 'S'; }
inline uint8_t side_of(unsigned char c) { return c == 'B' ? match::SIDE_BUY : match::SIDE_SELL; }

inline EnterOrder decode_enter(const unsigned char* p) {
  return {itch::be64(p + 1), itch::be64(p + 9), side_of(p[17]), itch::be32(p + 18), itch::be32(p + 22)};
}
inline CancelOrder decode_cancel(const unsigned char* p) {
  return {itch::be64(p + 1), itch::be32(p + 9)};
}
inline ReplaceOrder decode_replace(const unsigned char* p) {
  return {itch::be64(p + 1), itch::be64(p + 9), itch::be32(p + 17), itch::be32(p + 21)};
}

inline void encode_enter(unsigned char* p, const EnterOrder& m) {
  std::memset(p, 0, 26);
  p[0] = 'E';
  w64(p + 1, m.ref); w64(p + 9, m.stock); p[17] = side_char(m.side);
  w32(p + 18, m.shares); w32(p + 22, m.price);
}
inline void encode_cancel(unsigned char* p, const CancelOrder& m) {
  std::memset(p, 0, 13);
  p[0] = 'X';
  w64(p + 1, m.ref); w32(p + 9, m.shares);
}
inline void encode_replace(unsigned char* p, const ReplaceOrder& m) {
  std::memset(p, 0, 25);
  p[0] = 'R';
  w64(p + 1, m.orig); w64(p + 9, m.ref); w32(p + 17, m.shares); w32(p + 21, m.price);
}

// ---- outbound encode -------------------------------------------------------

inline void encode_accepted(unsigned char* p, uint64_t ref, uint32_t rested) {
  std::memset(p, 0, 13);
  p[0] = 'A'; w64(p + 1, ref); w32(p + 9, rested);
}
inline void encode_rejected(unsigned char* p, uint64_t ref, match::Reject reason) {
  std::memset(p, 0, 10);
  p[0] = 'J'; w64(p + 1, ref); p[9] = static_cast<unsigned char>(reason);
}
inline void encode_executed(unsigned char* p, const match::Fill& f) {
  std::memset(p, 0, 25);
  p[0] = 'F'; w64(p + 1, f.ref); w32(p + 9, f.shares); w32(p + 13, static_cast<uint32_t>(f.price));
  w64(p + 17, f.match_no);
}
inline void encode_canceled(unsigned char* p, uint64_t ref, uint32_t shares) {
  std::memset(p, 0, 13);
  p[0] = 'C'; w64(p + 1, ref); w32(p + 9, shares);
}

// ---- engine entry point ----------------------------------------------------

// Decode one inbound command and apply it to the engine. Unknown type or
// length mismatch yields a deterministic BAD_COMMAND rejection on ref 0.
template <class EngineT>
inline match::Outcome apply_command(EngineT& eng, const unsigned char* p, size_t len) {
  if (len == 0) return match::rejected(match::Reject::BAD_COMMAND);
  const unsigned char t = p[0];
  switch (t) {
    case 'E': {
      if (len != 26) return match::rejected(match::Reject::BAD_COMMAND);
      const auto m = decode_enter(p);
      return eng.submit(m.stock, m.ref, m.side, m.shares, m.price);
    }
    case 'X': {
      if (len != 13) return match::rejected(match::Reject::BAD_COMMAND);
      const auto m = decode_cancel(p);
      return eng.cancel(m.ref, m.shares);
    }
    case 'R': {
      if (len != 25) return match::rejected(match::Reject::BAD_COMMAND);
      const auto m = decode_replace(p);
      return eng.replace(m.orig, m.ref, m.shares, m.price);
    }
    default:
      return match::rejected(match::Reject::BAD_COMMAND);
  }
}

}  // namespace ouch
