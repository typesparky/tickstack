#pragma once
// Replay pipeline shared by the CLI, the golden test, and the crosscheck mode.
// mmap + sequential scan; book is updated in place; counts per type byte.
//
// Two container formats are supported and auto-detected from byte 0:
//   raw    — concatenated ITCH messages (FTP distribution)
//   prefix — [u16 BE length][message] records (emi.nasdaq.com HTTP samples)
// Prefix framing makes resync deterministic, so an unknown type advances by
// its declared length and is counted as an error instead of derailing.
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include "apply.hpp"
#include "book.hpp"
#include "fmt.hpp"
#include "itch.hpp"

struct ReplayOut {
  uint64_t msgs = 0, truncated = 0, errors = 0;
  uint64_t ns = 0;
  std::vector<uint64_t> counts = std::vector<uint64_t>(256, 0);
};

inline bool mmap_file(const char* path, const unsigned char*& base, size_t& size) {
  int fd = open(path, O_RDONLY);
  if (fd < 0) return false;
  struct stat st;
  if (fstat(fd, &st) != 0) { close(fd); return false; }
  size = size_t(st.st_size);
  if (size == 0) { close(fd); base = nullptr; return true; }
  void* m = mmap(nullptr, size, PROT_READ, MAP_PRIVATE, fd, 0);
  close(fd);
  if (m == MAP_FAILED) return false;
  madvise(m, size, MADV_SEQUENTIAL);
  base = static_cast<const unsigned char*>(m);
  return true;
}

inline void run_replay(const unsigned char* base, size_t size, uint64_t max_msgs,
                       bool prefix_mode, ReplayOut& out, book::Book& b) {
  const unsigned char* p = base;
  const unsigned char* end = base + size;
  auto t0 = std::chrono::steady_clock::now();
  while (p < end && out.msgs < max_msgs) {
    if (prefix_mode) {
      if (end - p < 2) { ++out.truncated; break; }
      const uint32_t declared = (uint32_t(p[0]) << 8) | p[1];
      if (end - p < 2 + declared) { ++out.truncated; break; }
      const size_t L = itch::len_of(p[2]);
      if (L == 0 || L != declared) {  // resync by declared length
        ++out.errors;
        p += 2 + declared;
        continue;
      }
      if (!apply_msg(b, p + 2, out.counts.data())) ++out.errors;
      p += 2 + declared;
    } else {
      const unsigned char t = *p;
      const size_t L = itch::len_of(t);
      if (L == 0) { ++out.errors; ++p; continue; }  // unresyncable; counted
      if (p + L > end) { ++out.truncated; break; }
      if (!apply_msg(b, p, out.counts.data())) ++out.errors;
      p += L;
    }
    ++out.msgs;
  }
  out.ns = uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                        std::chrono::steady_clock::now() - t0).count());
}

// Auto-detect: byte 0 is a known type in raw mode; prefix mode starts 0x00.
inline bool detect_prefix_mode(const unsigned char* base, size_t size) {
  return size != 0 && itch::len_of(base[0]) == 0;
}

inline void append_types(std::string& s, const std::vector<uint64_t>& counts) {
  for (unsigned t = 0; t < 256; ++t)
    if (counts[t]) s += "type " + std::string(1, char(t)) + " " + std::to_string(counts[t]) + "\n";
}

// Byte-exact summary pinned as the golden file.
inline std::string summary(const ReplayOut& o, const book::Book& b) {
  std::string s;
  s += "msgs " + std::to_string(o.msgs) + "\n";
  s += "truncated " + std::to_string(o.truncated) + "\n";
  s += "errors " + std::to_string(o.errors) + "\n";
  append_types(s, o.counts);
  s += "symbols " + std::to_string(b.symbol_count()) + "\n";
  s += "live " + std::to_string(b.live()) + "\n";
  char d[24];
  std::snprintf(d, sizeof d, "%016llx", (unsigned long long)b.digest());
  s += "digest " + std::string(d) + "\n";
  return s;
}

// Top-of-book per symbol, sorted by symbol bytes — format-parity with
// tools/crosscheck.py so the two outputs can be diffed directly.
inline std::string top_lines(const book::Book& b) {
  struct Top { std::string sym; uint64_t bp = 0, bs = 0, ap = 0, as = 0; bool hasb = false, hasa = false; };
  std::vector<uint64_t> c;
  b.canonical(c);
  std::vector<Top> tops;
  size_t i = 0;
  while (i < c.size()) {
    Top t;
    t.sym = fmt::sym_str(c[i++]);
    const uint64_t nb = c[i++];
    for (uint64_t k = 0; k < nb; ++k) {  // bid levels: price DESC; first = best
      if (k == 0) { t.bp = c[i]; t.bs = c[i + 1]; t.hasb = true; }
      i += 3 + 2 * c[i + 2];
    }
    const uint64_t na = c[i++];
    for (uint64_t k = 0; k < na; ++k) {  // ask levels: price ASC; first = best
      if (k == 0) { t.ap = c[i]; t.as = c[i + 1]; t.hasa = true; }
      i += 3 + 2 * c[i + 2];
    }
    tops.push_back(t);
  }
  std::sort(tops.begin(), tops.end(),
            [](const Top& a, const Top& z) { return a.sym < z.sym; });
  std::string s;
  for (const Top& t : tops) {
    s += "top " + t.sym + " ";
    s += t.hasb ? fmt::px(t.bp) : "-";
    s += " " + std::to_string(t.bs) + " ";
    s += t.hasa ? fmt::px(t.ap) : "-";
    s += " " + std::to_string(t.as) + "\n";
  }
  return s;
}

// Reduced format for the independent-decoder diff.
inline std::string crosscheck_out(const ReplayOut& o, const book::Book& b) {
  std::string s;
  s += "msgs " + std::to_string(o.msgs) + "\n";
  append_types(s, o.counts);
  s += top_lines(b);
  return s;
}
