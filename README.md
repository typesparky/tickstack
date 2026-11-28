# tickstack

A low-latency market-data stack, built end to end from a real Nasdaq feed.

I took one actual Nasdaq TotalView-ITCH trading day — **282 million
messages, 8.66 GB** — and ran it through everything a venue runs at scale:
a feed handler, an order book, a matching engine, an order gateway. Then I
built the measurement rig that most repos skip, so every number here is a
receipt, not a claim.

The part I care most about: **every optimization in this repo is proven to
change nothing.** Full internal state, hashed, before and after. If the
fast version disagrees with the slow version on a single word of state, it
doesn't ship.

## The receipts

| | |
|---|---|
| **2.18×** faster book (1267 → 585 ns/msg) | digest-identical, verified on a pinned 20M-message prefix |
| **1.83×** faster full-day replay (282M messages) | 2888 → 1576 ns/msg, and the day still reconciles: `live = 0` at close |
| **+49%** matching engine (133 → 89.5 ns/cmd) | the book's optimization findings transferred to the engine |
| **shard ≡ single** | 4 shard configs, per-stock state digests identical — sharding changes nothing |
| **11 bugs** caught before a human reviewed the code | including a missing price lock that existed in *both* the engine and its oracle |

## How verification works (the actual trick)

Every component is built twice, from two independent descriptions:

- the real implementation (C++20, tuned), and
- a naive spec-written oracle — the Python decoder is struct.unpack and
  dicts; the reference matcher is a linear scan.

The fuzzer feeds the same bytes to both and compares every outcome, the
full internal state, and a hash of the entire book — every 251 commands,
forever. Plus an internal-consistency checker that catches state
corruption the comparisons can't see.

When engine and oracle *agree* but the generator disagrees with both, that's
the most interesting bug of all: both implementations shared the same
conceptual omission (a missing price lock — a BUY@101300 happily filled a
SELL@101400).

3 × 10M ops on the book. 4 × 10M + 4 × 1M ops on the matching engine. 8
seeds. Zero divergences after the bugs were fixed — and the bugs that got
there first are listed in the docs, because the bug list is the lesson.

## The pipeline, in one breath

```
wire → NIC → DMA → RX ring → bypass → parse → sequence check
     → book → matching → gateway → fills out
```

Eleven one-liners that summarize each stage:

1. The packet is in memory before the CPU knows it exists.
2. Latency here is queueing and waking, not computing.
3. The fastest interrupt handler is no interrupt handler.
4. On real hardware the NIC answers *when*; on a VM only *what order*.
5. The decoder's only job is to be boring.
6. The feed lies sometimes; sequence numbers are how you know.
7. The book is two problems: a hot touch and a cold depth.
8. Matching is three lines of code wrapped in ten thousand lines of
   not-being-wrong.
9. Priority is a perishable asset — median tenure 115 milliseconds.
10. Locks manage sharing; sharding removes sharing.
11. One implementation is an opinion; three independent ones are evidence.

Every one of those has measured receipts behind it — see docs/.

## What's inside

```
src/itch.hpp        ITCH 5.0 codec — zero-copy, bounds-checked, 22 message types
src/book.hpp        L3 order book — slab orders, ordered levels, intrusive FIFO
src/match/          matching engine (price-locked crossing, atomic replace)
                    + symbol-sharded group + OUCH-like gateway codec
src/lockfree/       SPSC ring — cache-line isolated cursors, acquire/release
src/replay_lib.hpp  mmap replay pipeline + digest/summary/crosscheck output
tools/              replay, differential fuzzers, determinism checker,
                    churn analytics, pipeline benchmark
tests/              fuzzers, oracle models, golden pins, SPSC integrity test
docs/               the good stuff — see below
```

## Quick start

```sh
cmake -B build -G Ninja && ninja -C build

./build/tick_fuzz_match 1000000            # differential fuzz vs oracle
./build/tick_spsc_test                     # lock-free ring integrity
./build/tick_fuzz_sharded 500000 5EED 4    # sharded ≡ single, proven
./build/tick_determinism tests/data/match_2m.log 3   # same log, same digest
./build/tick_golden                        # pinned regression vs real ITCH day
```

Sample data and setup: `scripts/fetch_sample.sh`, `docs/SPEC.md`.

## Docs — the deep end

| Doc | What's in it |
|---|---|
| [docs/PIPELINE.md](docs/PIPELINE.md) | wire-to-fill, stage by stage, with the intuition |
| [docs/SPEC.md](docs/SPEC.md) | full spec sheet: every step, every optimization, every gotcha |
| [docs/GLOSSARY.md](docs/GLOSSARY.md) | every acronym, in plain language |
| [docs/M1.md](docs/M1.md) | ITCH codec + book: acceptance and receipts |
| [docs/M2.md](docs/M2.md) | matching engine + sharded pipeline: acceptance and receipts |
| [docs/R2_churn.md](docs/R2_churn.md) | what a full trading day actually looks like, measured |
| [research/](research/) | the optimization loop: hypotheses, scores, keeps and reverts |

## Measured microstructure (from the 282M-message day)

- 30M top-of-book changes; 106 per 1k messages on average, up to 372 in
  the closing hour
- Median queue at the touch: **200 shares, 1 order**. p99: 15 orders.
- Median time a level survives at the touch: **115 ms**
- Orders die by **cancel 82%**, replacement 14.5%, execution 3.7%
- Median order lifetime: **1.49 s**

Those numbers have opinions attached — see R2_churn.md for what they mean
for queue-position value.

## Honest limitations

- Runs on a shared virtualized server: numbers are **relative** (A/B on the
  same box), never absolute nanoseconds. kvm-clock gives me ordering, not
  truth.
- No kernel bypass yet (that's the M3 milestone: AF_XDP + eBPF timestamps +
  a kprobe flight recorder).
- One symbol's orders never span shards by construction; there is no
  cross-symbol risk netting here.

## Roadmap

- **M3** — AF_XDP kernel-bypass receive, eBPF RX timestamps, kprobe flight
  recorder, bypass-vs-kernel-stack A/B
- **M4** — perf-regression CI gate (the evaluator infra already exists)
- Research threads: order lifecycle deep-dive, burst modeling, liquidity
  profiles
