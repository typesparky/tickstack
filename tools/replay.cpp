// itch_replay: mmap a raw ITCH 5.0 file, feed the book, emit summaries.
//   itch_replay <file> [--max-msgs N] [--summary] [--crosscheck]
// Perf line goes to stderr so stdout stays byte-stable for goldens/diffs.
// Container format (raw vs u16-length-prefixed) is auto-detected.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "replay_lib.hpp"

int main(int argc, char** argv) {
  if (argc < 2) {
    std::fprintf(stderr, "usage: itch_replay <file> [--max-msgs N] [--summary] [--crosscheck]\n");
    return 2;
  }
  const char* path = argv[1];
  uint64_t max_msgs = ~0ULL;
  bool want_summary = false, want_crosscheck = false;
  for (int i = 2; i < argc; ++i) {
    if (!std::strcmp(argv[i], "--max-msgs") && i + 1 < argc) {
      max_msgs = std::strtoull(argv[++i], nullptr, 10);
    } else if (!std::strcmp(argv[i], "--summary")) {
      want_summary = true;
    } else if (!std::strcmp(argv[i], "--crosscheck")) {
      want_crosscheck = true;
    } else {
      std::fprintf(stderr, "unknown arg %s\n", argv[i]);
      return 2;
    }
  }

  const unsigned char* base = nullptr;
  size_t size = 0;
  if (!mmap_file(path, base, size)) {
    std::fprintf(stderr, "cannot mmap %s\n", path);
    return 2;
  }

  const bool prefix_mode = detect_prefix_mode(base, size);
  std::fprintf(stderr, "format %s\n", prefix_mode ? "prefix" : "raw");

  book::Book b;
  ReplayOut o;
  run_replay(base, size, max_msgs, prefix_mode, o, b);

  std::string out;
  if (want_summary) out += summary(o, b);
  if (want_crosscheck) out += crosscheck_out(o, b);
  if (!out.empty()) std::fputs(out.c_str(), stdout);

  std::fprintf(stderr, "ns %llu ns_per_msg %.2f msgs_per_s %.0f\n",
               (unsigned long long)o.ns,
               o.msgs ? double(o.ns) / double(o.msgs) : 0.0,
               o.ns ? double(o.msgs) / (double(o.ns) / 1e9) : 0.0);
  return 0;
}
