// churn: top-of-book churn, queue depth, and order-lifecycle statistics over
// an ITCH 5.0 replay (R2 research tool; numbers feed docs/R2_churn.md).
//
//   itch_churn <file> [--max-msgs N]
//
// Replays prefix-framed (or raw) ITCH through book::Book via apply_msg — the
// same loop as run_replay() — while a lightweight per-symbol top-of-book
// tracker fed from the same messages records churn/depth/lifecycle stats:
//   touch changes      — best bid/ask price changed (incl. appear/vanish)
//   depth at touch     — resting size + order count at best, sampled on touch
//                        changes and every 4096 messages across all symbols
//   touch lifetime     — how long a price level held best before displacement
//   order lifecycle    — add/replace -> full resolution (executed / deleted /
//                        cancelled-to-zero / replaced) message-time TTL
//   hourly buckets     — messages + touch changes per UTC hour
//   level concentration — share of resting size in the top decile of levels,
//                        sampled every 20M messages
// The real book runs in parallel for parity: runs of <= 20M messages verify
// the pinned 20M-prefix digest (research/PLAN.md), per-symbol tracker-vs-book
// top-of-book parity, and tracker live orders == book live. Full-day runs
// skip the canonical digest pass (too slow) and report live==0 instead.
// Reservoirs cap at 2^20 kept samples (Knuth R, fixed seed); mean/max are
// exact over all samples.
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>

#include <sys/resource.h>

#include "apply.hpp"
#include "book.hpp"
#include "itch.hpp"
#include "replay_lib.hpp"  // mmap_file, detect_prefix_mode

namespace {

constexpr uint64_t kHourNs = 3'600'000'000'000ULL;           // 1 h in ns
constexpr uint64_t kDigestPinned = 0x68cbd00e4567c3caULL;    // 20M-prefix pin
constexpr uint64_t kParityMaxMsgs = 20'000'000ULL;           // digest/parity gate
constexpr uint64_t kDepthEvery = 4096;                       // depth snapshot stride
constexpr uint64_t kConcEvery = 20'000'000;                  // concentration stride

struct Rng {
  uint64_t s;
  uint64_t operator()() {
    s ^= s >> 12;
    s ^= s << 25;
    s ^= s >> 27;
    return s * 0x2545F4914F6CDD1DULL;
  }
};

// Deterministic reservoir (Knuth R): keeps up to cap values; mean/max exact.
struct Res {
  std::vector<uint64_t> v;
  uint64_t n = 0, sum = 0, mx = 0;
  Rng rng{0x243F6A8885A308D3ULL};

  explicit Res(size_t cap) : v(cap) {}
  void add(uint64_t x) {
    sum += x;
    if (x > mx) mx = x;
    if (n < v.size()) {
      v[n++] = x;
      return;
    }
    const uint64_t j = rng() % ++n;
    if (j < v.size()) v[j] = x;
  }
  double mean() const { return n ? double(sum) / double(n) : 0.0; }
  std::vector<uint64_t> sorted() const {
    const size_t k = n < v.size() ? size_t(n) : v.size();
    std::vector<uint64_t> s(v.begin(), v.begin() + ptrdiff_t(k));
    std::sort(s.begin(), s.end());
    return s;
  }
};

struct Hour { uint64_t msgs = 0, bid_ch = 0, ask_ch = 0; };
struct Lvl { uint64_t sz = 0; uint32_t cnt = 0; };

// Per-symbol top-of-book tracker: price -> resting size / order count.
struct SymTop {
  std::map<uint64_t, Lvl> bid, ask;
  bool bid_v = false, ask_v = false;
  uint64_t bid_p = 0, ask_p = 0;          // cached best prices
  uint64_t bid_since = 0, ask_since = 0;  // when current best took over
};

struct RefState {
  uint64_t sym;     // packed 8-byte symbol image
  uint64_t ts;      // arrival timestamp (ns since midnight)
  uint32_t shares;  // remaining shares
  uint32_t price;   // resting price (raw ticks)
  uint8_t side;     // book::SIDE_BUY / SIDE_SELL
};

enum { R_EXEC = 0, R_DEL = 1, R_CAN = 2, R_REPL = 3 };

struct Tracker {
  std::unordered_map<uint64_t, uint32_t> ids;  // packed sym -> tops slot
  std::vector<SymTop> tops;
  std::unordered_map<uint64_t, RefState> refs;

  std::vector<Hour> hours = std::vector<Hour>(48);
  uint64_t bid_ch = 0, ask_ch = 0, touch_msgs = 0;

  Res tenure_bid{size_t(1) << 20}, tenure_ask{size_t(1) << 20};
  Res depth_bid{size_t(1) << 20}, depth_ask{size_t(1) << 20};      // size at best
  Res depth_bid_n{size_t(1) << 20}, depth_ask_n{size_t(1) << 20};  // orders at best
  Res ttl_exec{size_t(1) << 20}, ttl_del{size_t(1) << 20}, ttl_can{size_t(1) << 20};
  Res ttl_repl{size_t(1) << 20}, ttl_all{size_t(1) << 20};
  std::vector<double> conc;  // top-decile level-size share per checkpoint

  Tracker() { refs.reserve(size_t(1) << 22); }

  SymTop& top_for(uint64_t sym) {
    auto [it, ins] = ids.emplace(sym, uint32_t(tops.size()));
    if (ins) tops.emplace_back();
    return tops[it->second];
  }

  void hour_msgs(uint64_t ts) {
    ++hours[std::min<size_t>(ts / kHourNs, hours.size() - 1)].msgs;
  }

  // Touch-change bookkeeping for one symbol after one applied message.
  void touch(SymTop& s, uint64_t ts) {
    Hour& hr = hours[std::min<size_t>(ts / kHourNs, hours.size() - 1)];
    bool changed = false;
    if (s.bid.empty()) {
      if (s.bid_v) {  // best vanished
        ++bid_ch;
        ++hr.bid_ch;
        tenure_bid.add(ts - s.bid_since);
        s.bid_v = false;
        changed = true;
      }
    } else {
      const auto it = s.bid.rbegin();
      if (!s.bid_v || it->first != s.bid_p) {  // appeared or moved
        ++bid_ch;
        ++hr.bid_ch;
        if (s.bid_v) tenure_bid.add(ts - s.bid_since);
        s.bid_v = true;
        s.bid_p = it->first;
        s.bid_since = ts;
        depth_bid.add(it->second.sz);
        depth_bid_n.add(it->second.cnt);
        changed = true;
      }
    }
    if (s.ask.empty()) {
      if (s.ask_v) {  // best vanished
        ++ask_ch;
        ++hr.ask_ch;
        tenure_ask.add(ts - s.ask_since);
        s.ask_v = false;
        changed = true;
      }
    } else {
      const auto it = s.ask.begin();
      if (!s.ask_v || it->first != s.ask_p) {  // appeared or moved
        ++ask_ch;
        ++hr.ask_ch;
        if (s.ask_v) tenure_ask.add(ts - s.ask_since);
        s.ask_v = true;
        s.ask_p = it->first;
        s.ask_since = ts;
        depth_ask.add(it->second.sz);
        depth_ask_n.add(it->second.cnt);
        changed = true;
      }
    }
    if (changed) ++touch_msgs;
  }

  // Reduce ref by sh shares; a full reduction ends the order lifecycle.
  void reduce(uint64_t ref, uint32_t sh, uint64_t ts, int reason) {
    const auto it = refs.find(ref);
    if (it == refs.end()) return;
    RefState& r = it->second;
    SymTop& s = top_for(r.sym);
    auto& side = r.side == book::SIDE_BUY ? s.bid : s.ask;
    const auto lit = side.find(r.price);
    if (lit == side.end()) return;  // unreachable if invariants hold
    lit->second.sz -= sh;
    if (sh == r.shares) {
      if (--lit->second.cnt == 0) side.erase(lit);
      const uint64_t d = ts - r.ts;
      Res* dst = reason == R_EXEC ? &ttl_exec
                 : reason == R_DEL ? &ttl_del
                                   : reason == R_CAN ? &ttl_can : &ttl_repl;
      dst->add(d);
      ttl_all.add(d);
      refs.erase(it);  // r dangles from here; not touched again
    } else {
      r.shares -= sh;
    }
    touch(s, ts);
  }

  // Apply one message to the tracker. Call only when the real book accepted
  // the message, so the two can never diverge on stream violations.
  void observe(const unsigned char* mp, uint64_t ts) {
    switch (mp[0]) {
      case 'A':
      case 'F': {
        const auto m = itch::parse_add(mp);
        SymTop& s = top_for(m.stock);
        const uint8_t side = m.side == 'B' ? book::SIDE_BUY : book::SIDE_SELL;
        Lvl& lv = side == book::SIDE_BUY ? s.bid[m.price] : s.ask[m.price];
        lv.sz += m.shares;
        ++lv.cnt;
        refs.emplace(m.ref, RefState{m.stock, ts, m.shares, m.price, side});
        touch(s, ts);
        break;
      }
      case 'E': {
        const auto m = itch::parse_exec(mp);
        reduce(m.ref, m.shares, ts, R_EXEC);
        break;
      }
      case 'C': {  // execution price is informational; resting level unchanged
        const auto m = itch::parse_exec_price(mp);
        reduce(m.ref, m.shares, ts, R_EXEC);
        break;
      }
      case 'X': {
        const auto m = itch::parse_cancel(mp);
        reduce(m.ref, m.shares, ts, R_CAN);
        break;
      }
      case 'D': {
        const auto m = itch::parse_delete(mp);
        const auto it = refs.find(m.ref);
        if (it != refs.end()) reduce(m.ref, it->second.shares, ts, R_DEL);
        break;
      }
      case 'U': {
        const auto m = itch::parse_replace(mp);
        const auto it = refs.find(m.orig);
        if (it == refs.end()) break;
        const uint64_t sym = it->second.sym;
        const uint8_t side = it->second.side;
        reduce(m.orig, it->second.shares, ts, R_REPL);  // orig lifecycle ends
        SymTop& s = top_for(sym);                       // new order starts
        Lvl& lv = side == book::SIDE_BUY ? s.bid[m.price] : s.ask[m.price];
        lv.sz += m.shares;
        ++lv.cnt;
        refs.emplace(m.new_ref, RefState{sym, ts, m.shares, m.price, side});
        touch(s, ts);
        break;
      }
      default:
        break;  // valid but not book-affecting
    }
  }

  void cross_section() {  // depth snapshot across all symbols
    for (SymTop& s : tops) {
      if (!s.bid.empty()) {
        const Lvl& l = s.bid.rbegin()->second;
        depth_bid.add(l.sz);
        depth_bid_n.add(l.cnt);
      }
      if (!s.ask.empty()) {
        const Lvl& l = s.ask.begin()->second;
        depth_ask.add(l.sz);
        depth_ask_n.add(l.cnt);
      }
    }
  }

  void level_concentration() {  // share of resting size in top decile of levels
    std::vector<uint64_t> sz;
    uint64_t total = 0;
    for (SymTop& s : tops) {
      for (const auto& kv : s.bid) {
        sz.push_back(kv.second.sz);
        total += kv.second.sz;
      }
      for (const auto& kv : s.ask) {
        sz.push_back(kv.second.sz);
        total += kv.second.sz;
      }
    }
    if (sz.empty()) return;
    const size_t k = std::max<size_t>(1, sz.size() / 10);
    const size_t nth = sz.size() - k;
    std::nth_element(sz.begin() + ptrdiff_t(nth), sz.begin() + ptrdiff_t(nth), sz.end());
    uint64_t top = 0;
    for (size_t i = nth; i < sz.size(); ++i) top += sz[i];
    conc.push_back(double(top) / double(total));
  }

  // Per-symbol top-of-book parity vs book::Book canonical output (prefix runs).
  size_t parity_mismatches(const book::Book& b, size_t* syms) const {
    std::vector<uint64_t> c;
    b.canonical(c);
    size_t i = 0, mism = 0, n = 0;
    while (i < c.size()) {
      const uint64_t key = c[i++];
      ++n;
      const auto idit = ids.find(key);
      const SymTop* s = idit == ids.end() ? nullptr : &tops[idit->second];
      const uint64_t nb = c[i++];  // bid levels, price DESC
      if (nb == 0 && s && s->bid_v) ++mism;
      for (uint64_t k = 0; k < nb; ++k) {
        const uint64_t pr = c[i], tot = c[i + 1], cnt = c[i + 2];
        i += 3 + 2 * size_t(cnt);
        if (k == 0) {
          if (!s || !s->bid_v) { ++mism; continue; }
          const auto it = s->bid.rbegin();
          if (it->first != pr || it->second.sz != tot || it->second.cnt != cnt) ++mism;
        }
      }
      const uint64_t na = c[i++];  // ask levels, price ASC
      if (na == 0 && s && s->ask_v) ++mism;
      for (uint64_t k = 0; k < na; ++k) {
        const uint64_t pr = c[i], tot = c[i + 1], cnt = c[i + 2];
        i += 3 + 2 * size_t(cnt);
        if (k == 0) {
          if (!s || !s->ask_v) { ++mism; continue; }
          const auto it = s->ask.begin();
          if (it->first != pr || it->second.sz != tot || it->second.cnt != cnt) ++mism;
        }
      }
    }
    if (ids.size() != n) ++mism;  // symbol-set drift
    if (syms) *syms = n;
    return mism;
  }
};

std::string hms(uint64_t ns) {
  const uint64_t s = ns / 1'000'000'000ULL;
  char buf[16];
  std::snprintf(buf, sizeof buf, "%02llu:%02llu:%02llu", (unsigned long long)(s / 3600),
                (unsigned long long)((s / 60) % 60), (unsigned long long)(s % 60));
  return std::string(buf);
}

void pctl_line(const char* name, const Res& r) {
  const auto s = r.sorted();
  if (s.empty()) {
    std::printf("%s n 0 (no samples)\n", name);
    return;
  }
  const auto qv = [&](double p) {
    return s[size_t((p / 100.0) * double(s.size() - 1))];
  };
  std::printf("%s n %llu mean %.2f p10 %llu p50 %llu p90 %llu p99 %llu max %llu\n", name,
              (unsigned long long)r.n, r.mean(), (unsigned long long)qv(10),
              (unsigned long long)qv(50), (unsigned long long)qv(90),
              (unsigned long long)qv(99), (unsigned long long)r.mx);
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 2) {
    std::fprintf(stderr, "usage: itch_churn <file> [--max-msgs N]\n");
    return 2;
  }
  const char* path = argv[1];
  uint64_t max_msgs = ~0ULL;
  for (int i = 2; i < argc; ++i) {
    if (!std::strcmp(argv[i], "--max-msgs") && i + 1 < argc)
      max_msgs = std::strtoull(argv[++i], nullptr, 10);
    else {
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

  book::Book b;
  Tracker tr;
  std::vector<uint64_t> counts(256, 0);
  uint64_t msgs = 0, errors = 0, truncated = 0, first_ts = 0, last_ts = 0;

  const auto t0 = std::chrono::steady_clock::now();
  const unsigned char* p = base;
  const unsigned char* end = base + size;
  while (p < end && msgs < max_msgs) {
    const unsigned char* mp;
    if (prefix_mode) {
      if (end - p < 2) { ++truncated; break; }
      const uint32_t declared = (uint32_t(p[0]) << 8) | p[1];
      if (end - p < 2 + declared) { ++truncated; break; }
      const size_t L = itch::len_of(p[2]);
      if (L == 0 || L != declared) {  // resync by declared length
        ++errors;
        p += 2 + declared;
        continue;
      }
      mp = p + 2;
      p += 2 + declared;
    } else {
      const size_t L = itch::len_of(*p);
      if (L == 0) { ++errors; ++p; continue; }
      if (p + L > end) { ++truncated; break; }
      mp = p;
      p += L;
    }
    const uint64_t ts = itch::timestamp(mp);
    if (msgs == 0) first_ts = ts;
    last_ts = ts;
    if (!apply_msg(b, mp, counts.data())) ++errors;
    else tr.observe(mp, ts);
    tr.hour_msgs(ts);
    ++msgs;
    if ((msgs & (kDepthEvery - 1)) == 0) tr.cross_section();
    if (msgs % kConcEvery == 0) tr.level_concentration();
  }
  if (msgs > 0 && msgs % kConcEvery != 0) tr.level_concentration();
  const auto t1 = std::chrono::steady_clock::now();
  const uint64_t ns = uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count());

  const bool parity_run = msgs > 0 && msgs <= kParityMaxMsgs;
  uint64_t digest = 0;
  size_t parity_mism = 0, parity_syms = 0;
  if (parity_run) {
    digest = b.digest();
    parity_mism = tr.parity_mismatches(b, &parity_syms);
  }
  struct rusage ru;
  getrusage(RUSAGE_SELF, &ru);

  std::printf("== itch_churn ==\n");
  std::printf("file %s prefix_mode %d max_msgs %llu\n", path, int(prefix_mode),
              (unsigned long long)max_msgs);
  std::printf("msgs %llu truncated %llu errors %llu\n", (unsigned long long)msgs,
              (unsigned long long)truncated, (unsigned long long)errors);
  std::printf("elapsed_s %.1f ns_per_msg %.2f rss_max_kb %ld\n", double(ns) / 1e9,
              msgs ? double(ns) / double(msgs) : 0.0, ru.ru_maxrss);
  std::printf("live_book %zu live_tracker %zu live_match %d\n", b.live(), tr.refs.size(),
              b.live() == tr.refs.size() ? 1 : 0);
  std::printf("symbols_book %zu symbols_tracker %zu\n", b.symbol_count(), tr.ids.size());
  std::printf("first_ts %llu (%s UTC) last_ts %llu (%s UTC)\n",
              (unsigned long long)first_ts, msgs ? hms(first_ts).c_str() : "-",
              (unsigned long long)last_ts, msgs ? hms(last_ts).c_str() : "-");
  std::printf("counts A %llu F %llu E %llu C %llu X %llu D %llu U %llu\n",
              (unsigned long long)counts['A'], (unsigned long long)counts['F'],
              (unsigned long long)counts['E'], (unsigned long long)counts['C'],
              (unsigned long long)counts['X'], (unsigned long long)counts['D'],
              (unsigned long long)counts['U']);
  if (parity_run) {
    char d[24];
    std::snprintf(d, sizeof d, "%016llx", (unsigned long long)digest);
    std::printf("digest %s\n", d);
    if (msgs == kParityMaxMsgs)
      std::printf("digest_pin_ok %d (expected 68cbd00e4567c3ca at 20M, research/PLAN.md)\n",
                  digest == kDigestPinned ? 1 : 0);
    std::printf("tracker_parity_mismatches %zu over_syms %zu\n", parity_mism, parity_syms);
  }
  std::printf("hour msgs bid_best_ch ask_best_ch total_ch ch_per_1k\n");
  for (size_t h = 0; h < tr.hours.size(); ++h) {
    const Hour& hr = tr.hours[h];
    if (!hr.msgs) continue;
    const uint64_t tot = hr.bid_ch + hr.ask_ch;
    std::printf("%02zu %llu %llu %llu %llu %.3f\n", h, (unsigned long long)hr.msgs,
                (unsigned long long)hr.bid_ch, (unsigned long long)hr.ask_ch,
                (unsigned long long)tot, 1000.0 * double(tot) / double(hr.msgs));
  }
  const uint64_t tot_ch = tr.bid_ch + tr.ask_ch;
  std::printf("touch bid_changes %llu ask_changes %llu total %llu msgs_with_change %llu per_1k_msgs %.3f\n",
              (unsigned long long)tr.bid_ch, (unsigned long long)tr.ask_ch,
              (unsigned long long)tot_ch, (unsigned long long)tr.touch_msgs,
              msgs ? 1000.0 * double(tot_ch) / double(msgs) : 0.0);
  pctl_line("lifetime_bid_ns", tr.tenure_bid);
  pctl_line("lifetime_ask_ns", tr.tenure_ask);
  pctl_line("depth_bid_size", tr.depth_bid);
  pctl_line("depth_ask_size", tr.depth_ask);
  pctl_line("depth_bid_orders", tr.depth_bid_n);
  pctl_line("depth_ask_orders", tr.depth_ask_n);
  pctl_line("ttl_all_ns", tr.ttl_all);
  pctl_line("ttl_exec_ns", tr.ttl_exec);
  pctl_line("ttl_del_ns", tr.ttl_del);
  pctl_line("ttl_repl_ns", tr.ttl_repl);
  std::printf("end_mix executed %llu deleted %llu cancelled_full %llu replaced %llu live_end %zu\n",
              (unsigned long long)tr.ttl_exec.n, (unsigned long long)tr.ttl_del.n,
              (unsigned long long)tr.ttl_can.n, (unsigned long long)tr.ttl_repl.n,
              tr.refs.size());
  if (!tr.conc.empty()) {
    double cmin = 1.0, cmax = 0.0, csum = 0.0;
    for (double c : tr.conc) {
      cmin = std::min(cmin, c);
      cmax = std::max(cmax, c);
      csum += c;
    }
    std::printf("level_conc checkpoints %zu mean %.4f min %.4f max %.4f final %.4f\n",
                tr.conc.size(), csum / double(tr.conc.size()), cmin, cmax, tr.conc.back());
  }
  return 0;
}
