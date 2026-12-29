# tickstack

[![ci](https://github.com/typesparky/tickstack/actions/workflows/ci.yml/badge.svg)](https://github.com/typesparky/tickstack/actions/workflows/ci.yml)

An auto-researched, low-latency market data processing system, built end to end from a real Nasdaq feed.

I took one actual Nasdaq TotalView-ITCH trading day — **282 million
messages, 8.66 GB** — and ran it through everything a venue runs at scale:
a feed handler, an order book, a matching engine, an order gateway. Then I
built the measurement rig most repos skip — and pointed a scripted
**auto-research loop** at it: a deterministic evaluator that measured every
candidate change against a frozen control build, kept only digest-verified
wins, and auto-reverted a 2.26x regression along the way. Every number
here is a receipt, not a claim.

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

---

## Architecture — wire to fill

![tickstack architecture: wire → NIC → AF_XDP bypass → parse → sequence → book → matching → gateway, with the eBPF flight recorder instrumenting every hop, and the sharded SPSC pipeline](docs/assets/pipeline-architecture.svg)

**How to read it.** Green boxes are the measured fast path. The gray boxes
on top are what the kernel network stack would add — the +2–5µs of
interrupts, copies, and wakeups that kernel bypass removes (that's M3; the
purple dashed boxes). The bottom strip is the sharded pipeline: one feeder
thread routes every command by symbol into a lock-free SPSC ring, and each
ring feeds exactly one shard worker — a single-writer engine per shard, no
locks, because shards share nothing. The purple plane at the bottom is the
M3 flight recorder: eBPF hooks that measure every hop on this diagram
instead of trusting it.

A stage-by-stage walkthrough with the intuition behind each hop lives in
[docs/PIPELINE.md](docs/PIPELINE.md).

```mermaid
flowchart LR
    A["ITCH feed<br>282M msgs / day"] --> B["NIC RX ring<br>DMA"]
    B --> C["AF_XDP bypass<br>(M3)"]
    C --> D["parse + validate<br>ITCH 5.0"]
    D --> E["sequence check<br>gap = recovery"]
    E --> F["order book<br>89.5 ns/cmd"]
    F --> G["matching<br>price-locked FIFO"]
    G --> H["gateway<br>fills out"]
    R["eBPF flight recorder<br>(M3)"] -.-> D
    R -.-> F
    R -.-> G
```

---

## Results — before and after, plotted

All seven charts come from measured runs on the real Nasdaq day. SVG
sources are in `docs/assets/` if you want to restyle or re-derive them.

### 1. The optimization loop — book cost per message

![Book update cost per message across the optimization loop](docs/assets/optimization-loop.svg)

Each bar is the book's cost per message after a kept change, measured on a
pinned 20M-message prefix with interleaved A/B runs (host noise cancels;
within-run ratios decide). The big win came from a research loop that found
sequential Nasdaq order references cluster catastrophically in naive open
addressing — that variant was **2.26× slower** and got reverted — and that
multiplicative key mixing flips it into a large win. Two wins on
independent hot paths composed super-multiplicatively.

### 2. Full-day holdout — never tuned on, used once

![Full-day holdout before and after](docs/assets/fullday-holdout.svg)

The entire 282M-message day, replayed cold (from disk) and warm (from page
cache), before and after. −32% cold and −45% warm, and the resulting state
is byte-identical: same book, same fills, `live = 0` at close.

### 3. Capacity per core — the bottom line

![Throughput per core](docs/assets/capacity-core.svg)

Sustained messages per second per core on the day-average mix and on the
worst-case deep-book segment. Same infrastructure handles twice the feed;
the same feed runs with 2× burst headroom at the open — which is where
missed quotes become missed fills.

### 4. The finding transferring to the engine

![Ref-index policy on the matching engine](docs/assets/engine-ref-index.svg)

The book's winning ref-index policy, plugged into the matching engine.
Outcomes fuzz-identical; a third faster with zero behavioral change.
Research findings only count if they transfer.

### 5. How the day churns

![Touch changes per hour](docs/assets/churn-hourly.svg)

Top-of-book changes per 1k messages, by hour. Pre-market and the closing
auction churn several times harder per message than the regular session —
few quotes absorbing many revisions. Peak-volume hours are the calmest
per message.

### 6. Queue depth at the touch

![Queue depth percentiles](docs/assets/queue-depth.svg)

Resting size at the best bid, percentiles over 14.8M samples (log scale).
Median touch queue: 200 shares behind one order. The p99 tail reaches
29,300 — which is also why level-aggregate drift shows up in exactly
those deep levels.

### 7. How orders die

![Order end states](docs/assets/order-endstate.svg)

Of 146.7M order-ends (reconciled exactly against adds plus
replace-starts): 81.8% deleted, 14.5% replaced, 3.7% executed. Fills are
the exception. Cancel ratio ≈ 22:1 against fills — a flow-toxicity
signal, and the reason the FIFO hot path is optimized for churn.

---

## How verification works (the actual trick)

Every component is built twice, from two independent descriptions:

- the real implementation (C++20, tuned), and
- a naive spec-written oracle — the Python decoder is `struct.unpack` and
  dicts; the reference matcher is an ordered-map model.

The fuzzer feeds the same bytes to both and compares every outcome, the
full internal state, and a hash of the entire book. Plus an
internal-consistency checker that catches state corruption the
comparisons can't see (stale index mappings, level totals drifting from
their orders).

When engine and oracle agree but the generator disagrees with both, that's
the most interesting bug of all: both implementations shared the same
conceptual omission (a missing price lock — a BUY@101300 happily filled a
SELL@101400).

3 × 10M ops on the book. 4 × 10M + 4 × 1M ops on the matching engine.
4 sharded-equivalence runs. 8 seeds. Zero divergences after the bugs were
fixed — and the bug list is the lesson, not a footnote.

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

Every one of those has measured receipts behind it — [docs/PIPELINE.md](docs/PIPELINE.md)
walks each stage with the intuition.

## Measured microstructure (from the 282M-message day)

- 30M top-of-book changes; 106 per 1k messages on average, up to 372 in
  the closing hour
- Median queue at the touch: 200 shares, 1 order. p99: 15 orders.
- Median time a level survives at the touch: 115 ms
- Orders die by cancel 82%, replacement 14.5%, execution 3.7%
- Median order lifetime: 1.49 s

Those numbers have opinions attached — see [docs/R2_churn.md](docs/R2_churn.md).

## What's inside

```
src/itch.hpp        ITCH 5.0 codec — zero-copy, bounds-checked, 22 message types
src/book.hpp        L3 order book — slab orders, ordered levels, intrusive FIFO
src/match/          matching engine (price-locked crossing, atomic replace)
                    + symbol-sharded group + OUCH-like gateway codec
src/lockfree/       SPSC ring — cache-line isolated cursors, acquire/release
src/replay_lib.hpp  mmap replay pipeline + digest/summary/crosscheck output
tools/              replay, differential fuzzers, determinism checker,
                    churn analytics, sharded pipeline benchmark
tests/              fuzzers, oracle models, golden pins, SPSC integrity test
docs/               architecture, spec sheet, glossary, per-milestone receipts
```

## Quick start

```sh
cmake -B build -G Ninja && ninja -C build

./build/tick_fuzz_match 20000              # differential fuzz vs oracle, ~4s
./build/tick_fuzz_match 100000             # ~26s: the oracle scan is superlinear
./build/tick_spsc_test                     # lock-free ring integrity
./build/tick_fuzz_sharded 20000 5EED 4     # sharded ≡ single, proven, ~4s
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
