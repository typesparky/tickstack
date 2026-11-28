#pragma once
// Tiny formatting helpers shared by replay, goldens, and the Python crosscheck.
// Byte-exact output parity between C++ and Python is a test requirement.
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

namespace fmt {

inline std::string sym_str(uint64_t key) {
  char b[9];
  std::memcpy(b, &key, 8);
  b[8] = '\0';
  return std::string(b, 8);
}

// uint32 fixed-point, 4 implied decimals -> "10.0000"
inline std::string px(uint64_t raw) {
  char b[24];
  int n = std::snprintf(b, sizeof b, "%llu.%04llu",
                        (unsigned long long)(raw / 10000), (unsigned long long)(raw % 10000));
  return std::string(b, size_t(n));
}

}  // namespace fmt
