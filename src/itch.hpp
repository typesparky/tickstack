#pragma once
// ITCH 5.0 codec: zero-copy views over a contiguous buffer.
// All integers are big-endian; prices are uint32 fixed-point with 4 implied
// decimals. Message layouts per Nasdaq TotalView-ITCH 5.0 spec; the common
// prefix on every message is: type(1) stock_locate(2) tracking(2) timestamp(6).
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace itch {

inline uint16_t be16(const unsigned char* p) {
  uint16_t v; std::memcpy(&v, p, 2); return __builtin_bswap16(v);
}
inline uint32_t be32(const unsigned char* p) {
  uint32_t v; std::memcpy(&v, p, 4); return __builtin_bswap32(v);
}
inline uint64_t be64(const unsigned char* p) {
  uint64_t v; std::memcpy(&v, p, 8); return __builtin_bswap64(v);
}
inline uint64_t be48(const unsigned char* p) {
  return (uint64_t(be16(p)) << 32) | be32(p + 2);
}
// 8-byte symbol packed into a uint64 (raw byte image, LE order on x86).
inline uint64_t sym8(const unsigned char* p) {
  uint64_t v; std::memcpy(&v, p, 8); return v;
}

// Total message length per type byte (incl. type), 0 = unknown to this codec.
inline constexpr uint8_t len_of(unsigned char t) {
  switch (t) {
    case 'S': return 12;  // System Event
    case 'R': return 39;  // Stock Directory
    case 'H': return 25;  // Stock Trading Action
    case 'Y': return 20;  // Reg SHO Restriction
    case 'L': return 26;  // Market Participant Position
    case 'V': return 35;  // MWCB Decline Level
    case 'W': return 12;  // MWCB Status
    case 'K': return 28;  // IPO Quoting Period Update
    case 'J': return 35;  // LULD Auction Collar
    case 'h': return 21;  // Operational Halt
    case 'A': return 36;  // Add Order (no MPID)
    case 'F': return 40;  // Add Order with MPID
    case 'E': return 31;  // Order Executed
    case 'C': return 36;  // Order Executed With Price
    case 'X': return 23;  // Order Cancel
    case 'D': return 19;  // Order Delete
    case 'U': return 35;  // Order Replace
    case 'P': return 44;  // Trade (non-cross)
    case 'Q': return 40;  // Cross Trade
    case 'B': return 19;  // Broken Trade
    case 'I': return 50;  // Net Order Imbalance Indicator
    case 'N': return 20;  // Retail Price Improvement Indicator
    default:  return 0;
  }
}

inline uint64_t timestamp(const unsigned char* p) { return be48(p + 5); }

struct AddMsg      { uint64_t ref; unsigned char side; uint32_t shares; uint64_t stock; uint32_t price; };
struct ExecMsg     { uint64_t ref; uint32_t shares; };
struct ExecPriceMsg{ uint64_t ref; uint32_t shares; unsigned char printable; uint32_t price; };
struct CancelMsg   { uint64_t ref; uint32_t shares; };
struct DeleteMsg   { uint64_t ref; };
struct ReplaceMsg  { uint64_t orig, new_ref; uint32_t shares; uint32_t price; };

inline AddMsg parse_add(const unsigned char* p) {
  return {be64(p + 11), p[19], be32(p + 20), sym8(p + 24), be32(p + 32)};
}
inline ExecMsg parse_exec(const unsigned char* p) {
  return {be64(p + 11), be32(p + 19)};
}
inline ExecPriceMsg parse_exec_price(const unsigned char* p) {
  return {be64(p + 11), be32(p + 19), p[23], be32(p + 24)};
}
inline CancelMsg parse_cancel(const unsigned char* p) {
  return {be64(p + 11), be32(p + 19)};
}
inline DeleteMsg parse_delete(const unsigned char* p) {
  return {be64(p + 11)};
}
inline ReplaceMsg parse_replace(const unsigned char* p) {
  return {be64(p + 11), be64(p + 19), be32(p + 27), be32(p + 31)};
}

}  // namespace itch
