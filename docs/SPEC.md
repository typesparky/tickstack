# tickstack — full spec sheet

End-to-end build log, design decisions, measured results, and the
practitioner nuances behind every layer. Written for the engineer who inherits
this repo, and for anyone comparing it against institutional practice.

---

## 0. Mission and ground rules

Build a real low-latency market-data and order-path stack — feed handler,
order book, matching engine, gateway — plus the measurement tooling that makes
every claim falsifiable. Institutional analogue: a ticker plant + internal
matching engine + execution gateway at small scale.

Ground rules:
1. **Determinism first.** Every component's state is a pure function of its
   input log. No wall clock in any hot path. This is what makes golden pins,
   differential fuzzing, and event-sourced replay possible.
2. **Every optimization must prove zero behavioral change.** Digest equality
   against pre-optimization pins is the promotion gate.
3. **Relative numbers only** on shared virtualized infrastructure. Absolute
   latency claims from a kvm-clock VM are marketing, not engineering.
4. **The oracle is written from the spec, not from the implementation.**
   Sharing code with the thing under test shares its bugs.

---

## 1. Environment audit (M0) — run this before believing any number

| Check | Command / signal | Why it matters |
|---|---|---|
| Kernel + BTF | `ls /sys/kernel/btf/vmlinux` | CO-RE eBPF without kernel headers; kernel 5.8+ for the features we need |
| XDP native support | compile + `ip link set dev eth0 xdp obj ...` then `bpftool net show` | "driver" mode vs "generic/skb" — generic silently loses the bypass story |
| TSC flags | `grep constant_tsc /proc/cpuinfo` | no `constant_tsc`/`nonstop_tsc` → kvm-clock → absolute latency numbers are garbage |
| Clocksource | `/sys/.../current_clocksource` | tsc vs kvm-clock vs acpi_pm |
| CPU isolation | cgroup `cpu.max`, `nproc` | shared vCPU = noisy-neighbor jitter; quota=0 means unbounded but contended |
| NIC driver | `ethtool -i` | virtio_net supports native XDP but has NO hardware timestamps |
| Disk | `df`, sustained read rate | mmap replay timing includes page-fault stalls — know your floor |

Consequences adopted in this repo: all latency claims are same-box,
same-boot, interleaved A/B ratios. Never absolute numbers.

## 2. Data pipeline

- Source: Nasdaq TotalView-ITCH 5.0 sample day (07302019), free/public.
- **Format trap:** the FTP distribution is raw concatenated messages; the
  emi.nasdaq.com HTTP samples are **prefix-framed** `[u16 BE length][message]`
  (MoldUDP64 payload blocks). Auto-detect from byte 0: known type byte → raw;
  else prefix. In prefix mode an unknown type resyncs deterministically by its
  declared length. In raw mode a garbage byte is unresyncable — count it and
  stop pretending.
- **"Accidentally synced" hazard:** a parser that skips unknown bytes can
  produce perfect-looking per-type counts while reporting millions of
  silent errors. A decoder that counts errors correctly looks WRONG next to
  one that doesn't. Gate on `errors == 0`, never on counts alone.
- Sample facts: 8,661,679,413 B raw / 3,662,140,094 B gz; 282,229,684
  messages; 8,841 symbols; `live = 0` at close (every add resolved — the
  conservation invariant that proves the book consumes exactly what the feed
  emits); full-day digest `39b4af6038c240ec`.

## 3. ITCH 5.0 codec spec

- Common header: type(1) stock_locate(2) tracking(2) timestamp(6, ns since
  midnight, u48 BE). Length table per type byte as a constexpr switch —
  never designated array initializers (`['A']=36` is a GNU extension).
- Zero-copy views over mmap'd memory; bounds check per message.
- **Nuances the hard way:**
  - The stock field is **8 raw bytes**, not an integer. Writing it with a
    BE integer writer byte-swaps your symbol keys versus any model that
    memcpy'd the string. Symbols are bytes; treat them as bytes.
  - Price = uint32 fixed point, 4 implied decimals. Print via integer
    div/mod, never float (format parity with independent decoders is a test
    requirement).
  - Order Executed With Price ('C') carries an execution price that is
    informational only — the resting order's level is unchanged.
  - Message lengths (total, incl. type): S12 R39 H25 Y20 L26 V35 W12 K28
    J35 h21 A36 F40 E31 C36 X23 D19 U35 P44 Q40 B19 I50 N20.

## 4. Order book spec

- L3 orders in a slab + free list (stable indices, no per-order allocation);
  levels in ordered maps per side (std::greater for both; bids iterate
  forward = price DESC, asks in reverse = ASC); intrusive doubly-linked FIFO
  per level preserving priority.
- Semantics locked by tests: partial execute/cancel keeps priority; full
  removal on zero; **replace loses priority** (remove + append) and the
  replace's remaining shares rest at the new price.
- Canonical serialization (the single test oracle):
  per symbol (key ascending): key, n_bid_levels, per level (price DESC):
  price, total, count, FIFO (id, shares)..., n_ask_levels, same price ASC.
  Digest = FNV-1a over the words. Two implementations agree iff digests and
  word streams agree.
- **Bugs the differential harness caught in the first 200k ops** (each a
  class of real production bug):
  1. Symbol byteswap (integer-writer on a byte field).
  2. Wrong symbol index on slab reuse (`size()-1` vs intern's return).
  3. Phantom empty levels in the reference (price keys outliving their last
     order) — empty levels must be erased, or canonical diverges.
  4. Ask-side canonical ordering — with one comparator type for both sides,
     asks must be emitted in reverse.
  5. Container-format misassumption (§2).

## 5. Verification stack (the part most repos skip)

1. **Golden pins**: byte-exact replay summary (counts by type, symbols,
   live orders, state digest) pinned with a recorded `max_msgs` scope header
   so verification can't silently scan the whole file.
2. **Differential fuzz**: deterministic generator emits valid streams
   (every cancel/execute/replace references a live order; shares never
   exceed resting) and mirrors each op into a naive reference model. The
   model is written from the SPEC — sharing implementation code shares bugs.
   Digest compare + full canonical compare on a schedule + per-command
   Outcome equality.
3. **Independent-decoder crosscheck**: a second decoder in a different
   language (Python, struct.unpack, dict model) written from the spec.
   Byte-exact output diff including top-of-book. Catches offset errors,
   framing assumptions, and format ambiguity that same-language tests
   normalize away.
4. **Invariant gates**: `errors == 0`, `truncated == 0`, conservation
   (`live == 0` at end of day), digest pins.
5. **Internal-consistency checker** (`internals_ok`): every `by_id_` entry
   points to a live FIFO slot holding the same id; every FIFO slot has a
   `by_id_` entry; free-list slots are outside all FIFOs; per-level
   total == Σ shares, count == FIFO length. **Canonical is blind to
   by_id_ ghosts — this checker is not.**
6. Acceptance: 3 × 10M ops differential fuzz (M1), byte-exact crosscheck vs
   Python on 1M synthetic + 2M real messages, golden PASS.

## 6. Performance research protocol (the loop that found 2.18×)

- **Fixed evaluator, versioned and hashed** (`research/score.sh`): rebuild,
  fuzz guardrail, then interleaved A/B — variant vs control — on the pinned
  20M-message prefix, 3 rounds, medians. Emits JSON.
- **Within-run ratio decides**; cross-time comparisons carry ±4% host drift
  on shared vCPUs (measured, then designed around).
- **Correctness anchor**: any variant must reproduce the pinned digest
  `68cbd00e4567c3ca` on the 20M prefix. Faster + different digest = failure.
- One hypothesis per iteration; ledger every keep/revert; stop on two flat
  iterations.
- Full 282M-message day = untouched holdout, used once at the end.

### Results

| # | Hypothesis | Ratio | Decision |
|---|---|---|---|
| H1 | Template extraction (level/ref index policies) | 1.0061 | kept (enablement) |
| H2 | Open-addressing ref index, identity-mapped keys | **2.2578** | reverted — sequential Nasdaq refs cluster in power-of-2 linear probing |
| H2b | Same + multiplicative key mixing (ref·φ, high bits) | 0.7358 | kept |
| H3 | Mixed-hash level index, sorted-on-demand canonical | 0.6885 | kept |
| H6 | Composition | 0.4376 | kept — super-multiplicative |
| H4 | Order slab 40→32 B (sym u16, guarded cap) | — | kept (cross-time −4.7%, RSS −13 MB) |
| H5 | Hashed symbol interning | 1.007 | reverted (noise) → stop |

**Net: 1267.5 → ~585 ns/msg on the pinned prefix (2.18×); full-day holdout
2888 → 1576 ns/msg (1.83×); digest-identical; RSS −120 MB.**

### The knowhow inside those numbers

- **Sequential keys poison identity-mapped open addressing.** Nasdaq order
  refs ascend all day; `ref & (cap-1)` parks every new order next to the
  last, growing probe clusters that backward-shift deletion then walks on
  ~120M delete messages. One multiply scatters it. Corollary: prices are
  quasi-sequential too — same mixing applies to level indexes.
- **Wins on independent hot paths compose super-multiplicatively** (measured
  −56% vs −49% predicted): shrinking both indexes improves cache locality of
  both.
- **Shared-body changes are invisible to within-run A/B** (control and
  variant mutate together) — decide those cross-time against the previous
  kept score and say so in the ledger.
- **internals_ok-style invariants catch what canonical cannot**: canonical
  walks FIFOs, so a stale `by_id_` entry (id → foreign slot) is invisible to
  state equality but corrupts the next cancel. Ghost entries are the
  classic slab+map failure mode.

## 7. Matching engine + gateway spec (M2)

- `match::Engine`: single-writer, event-sourced. submit crosses opposite
  side best-first, FIFO within level, **at the resting price**; remainder
  rests at its own price, FIFO tail. Partial cancel keeps priority. Replace
  is **atomic** — new leg validated (duplicate ref, zero shares) before the
  original is canceled — and loses priority, and may cross immediately.
- **Price lock**: a limit only crosses levels its price actually beats.
  Both the first engine draft and the first reference draft omitted it —
  the fuzzer caught a marketable BUY@101300 filling a resting SELL@101400
  within 200 ops. Also: both side maps share one comparator (`greater`), so
  best-ask iteration is `rbegin()`-equivalent — get this wrong and you fill
  against the worst price first.
- Match numbers ascend from 1 and are part of the canonical state.
- `ouch.hpp`: OUCH-like wire codec (E/X/R inbound; A/J/F/C outbound),
  BE integers, total-length table per type. The codec is load-bearing:
  the determinism test replays logs through it.
- **Engine invariants** (`internals_ok` adapted): by_id_ ↔ FIFO consistency,
  per-level total/count, free-list hygiene.
- Gateway semantics: on an accepted order, Accepted precedes Executed
  messages; on replace, Canceled(orig) precedes the new leg's events; on
  reject, exactly one Rejected with a reason code. A canceled-then-rejected
  replace must not lose the original (atomicity).
- Verification: differential fuzz vs the naive oracle (now map/deque based —
  simple, but de-quadratic'd: per-side ordered maps, deque FIFOs, by_id_
  only for share lookups), determinism (same log → same digest across
  passes, processes, and cores), outbound-codec round-trip per command.
- **Bugs the M2 fuzz caught before any human reviewed the code**:
  1. Missing price lock in BOTH implementations (the oracle shared the
     blind spot — different-oracle testing is necessary, not sufficient).
  2. Replace leaked the replaced order's shares into the level total
     (`lv.total` never decremented) — totals drifted +734 shares on a
     single level while Outcomes looked perfect.
  3. Replace double-counted `cmds_` (submit increments internally).
  4. Generator use-after-swap: `Live& l = pool_[i]`, then swap-pop on
     zero — the emit that followed encoded the swapped-in order's id.
     The reference canceled order 60 while the wire carried X(83, 4).
  5. Reference canonical counted empty-level husks; the engine erases
     them — empty levels must vanish everywhere or nowhere.

## 8. Measured microstructure facts (R2, full day) and their trading weight

| Fact | Number | So what |
|---|---|---|
| Touch changes | 30.0M per day, 106.3 per 1k msgs (82–390/hr band) | the top of book is a churn firehose; strategies react here or not at all |
| Depth at touch | median 200 shares; 1 order at best (median); p99 15 orders | median queue position = 1 order deep — being first matters, being fifth rarely fills |
| Touch-level lifetime | median ~115 ms; p90 ~20 s | queue priority is a fast-decaying asset; minutes-old priority is usually stale |
| Order TTL | median 1.49 s; executed-only median 7.68 s | survival to fill is rare and slow; most orders die by cancel |
| End state | 81.8% deleted, 14.5% replaced, **3.7% executed** | cancel ratio is the toxicity/flow-quality proxy; fills are the exception |
| Reconciliation | 146.7M ends = 125.5M adds + 21.3M replace-starts (exact) | the book conserves; measurement is trustworthy |

Design consequences encoded in M2: O(1) intrusive FIFO ops (p99 queue = 15
orders), priority semantics that assume decay, fill simulation that treats
fills as the tail case.

## 9. Performance methodology nuances (what pros do differently)

- **Warm vs cold is a factor of 18** on this workload (194 vs 3578 ns/msg) —
  and a full 8.66 GB file cannot be warm-cached in 7.8 GB RAM, so full-day
  passes measure page-fault stalls too. State which one you measured.
- **Interleave A/B runs**; medians, not means. A single number from a shared
  vCPU is a coin flip.
- **Control binaries drift**; re-baselining mid-loop invalidates every prior
  comparison — version the evaluator instead.
- **Dense-window debugging**: when a differential fuzz fails at op N, compare
  canonical state EVERY op below N to find the first divergence op, then
  dump the last commands. The M2 price-lock and total-leak bugs were found
  in minutes this way.
- **The oracle can share your bug**: when engine and reference agree but the
  generator disagrees with both, suspect a shared conceptual omission (the
  price lock). A third opinion — the generator's pool invariants — broke the
  tie.

## 10. Cumulative numbers (as of this spec)

- ITCH codec + book: 2.18× faster on pinned prefix, 1.83× on full day,
  digest-identical.
- Matching engine: differential-fuzz clean across 8 seeds (200k smoke) with
  acceptance-scale runs in flight; determinism harness in place
  (same log → same digest across passes/processes/cores).
- R2 analytics: 30M touch changes, queue-depth/TTL/tenure distributions,
  end-state mix, all reconciled exactly against the M1 book.

## 11. What remains (M3/M4)

- M3: AF_XDP kernel-bypass receive path + eBPF RX timestamps + kprobe flight
  recorder; bypass-vs-kernel-stack A/B on the same box.
- M4: perf-regression CI gate driven by `research/score.sh`-style
  evaluators (the infrastructure already exists), plus the full writeup.
- The four queued microstructure research threads: order lifecycle deep-dive,
  churn (done, R2), burst modeling (feeds M3 stress), liquidity profiles.
