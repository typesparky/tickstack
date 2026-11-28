// Golden regression: replay the Nasdaq sample (or a prefix) and compare the
// byte-exact summary against the pinned file. The pipeline is deterministic,
// so any behavioral drift — codec offsets, book semantics, dispatch, container
// format handling — changes the summary and fails.
//
// Pin format: "max_msgs <N>\n" header (the pinned replay scope, unlimited =
// 18446744073709551615) followed by the exact summary output.
//
//   tick_golden [--update] [--max-msgs N] [--file PATH] [--pin PATH]
//
// First run with data present: tick_golden --update --max-msgs 20000000
// Exit codes: 0 pass/pin, 1 mismatch, 2 data missing, 3 pin malformed/missing.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "replay_lib.hpp"

int main(int argc, char** argv) {
  const char* file = "tests/data/sample.itch";
  const char* pin = "tests/data/sample_summary.golden";
  bool update = false;
  uint64_t max_msgs = ~0ULL;
  for (int i = 1; i < argc; ++i) {
    if (!std::strcmp(argv[i], "--update")) update = true;
    else if (!std::strcmp(argv[i], "--max-msgs") && i + 1 < argc) max_msgs = std::strtoull(argv[++i], nullptr, 10);
    else if (!std::strcmp(argv[i], "--file") && i + 1 < argc) file = argv[++i];
    else if (!std::strcmp(argv[i], "--pin") && i + 1 < argc) pin = argv[++i];
    else { std::fprintf(stderr, "unknown arg %s\n", argv[i]); return 2; }
  }

  const unsigned char* base = nullptr;
  size_t size = 0;
  if (!mmap_file(file, base, size)) {
    std::fprintf(stderr, "sample missing (%s): run scripts/fetch_sample.sh, then tick_golden --update\n", file);
    return 2;
  }

  if (update) {
    const bool prefix_mode = detect_prefix_mode(base, size);
    book::Book b;
    ReplayOut o;
    run_replay(base, size, max_msgs, prefix_mode, o, b);
    char header[64];
    std::snprintf(header, sizeof header, "max_msgs %llu\n", (unsigned long long)max_msgs);
    const std::string s = std::string(header) + summary(o, b);
    FILE* f = std::fopen(pin, "wb");
    if (!f) { std::fprintf(stderr, "cannot write %s\n", pin); return 2; }
    std::fwrite(s.data(), 1, s.size(), f);
    std::fclose(f);
    std::printf("pin written: %s (%zu bytes, max_msgs=%llu)\n",
                pin, s.size(), (unsigned long long)max_msgs);
    return 0;
  }

  FILE* f = std::fopen(pin, "rb");
  if (!f) { std::fprintf(stderr, "pin missing (%s): run tick_golden --update once\n", pin); return 3; }
  std::string want;
  char buf[4096];
  size_t n;
  while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) want.append(buf, n);
  std::fclose(f);

  uint64_t pin_max = ~0ULL;
  if (std::sscanf(want.c_str(), "max_msgs %llu\n", (unsigned long long*)&pin_max) != 1) {
    std::fprintf(stderr, "pin malformed (no max_msgs header): re-pin with tick_golden --update\n");
    return 3;
  }

  const bool prefix_mode = detect_prefix_mode(base, size);
  book::Book b;
  ReplayOut o;
  run_replay(base, size, pin_max, prefix_mode, o, b);
  char header[64];
  std::snprintf(header, sizeof header, "max_msgs %llu\n", (unsigned long long)pin_max);
  const std::string s = std::string(header) + summary(o, b);

  if (want == s) {
    std::printf("golden PASS msgs=%llu\n", (unsigned long long)o.msgs);
    return 0;
  }
  std::fprintf(stderr, "golden FAIL\n--- pinned ---\n%s\n--- actual ---\n%s\n", want.c_str(), s.c_str());
  return 1;
}
