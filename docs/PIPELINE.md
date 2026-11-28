# PIPELINE.md — wire to fill, every stage, with the intuition

The packet's journey through a low-latency system, stage by stage: what
physically happens, the details practitioners know, what tickstack does at
each stage, and where latency hides. Numbers marked ◊ are indicative
industry figures; unmarked numbers are measured in this repo.

```
wire → NIC → DMA → RX ring → (kernel stack OR bypass) → parse → sequence
     → book update → matching → gateway → order out
       ↓ eBPF/timestamps/flight recorder instrument every hop (M3)
```

The same pipeline, renderable:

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

## Stage 0 — The wire and the NIC: the packet is in memory before the CPU knows it exists

**What happens.** Bytes arrive at the PHY, the MAC validates the frame, and
the NIC's DMA engine writes the packet directly into host memory — into a
pre-allocated **RX descriptor ring** — updating a **done descriptor**. The
CPU is not involved. Latency from here is about how fast software *notices*.

**Pro nuances:**
- Descriptor rings are the universal shape: NIC queue, AF_XDP Fill/Completion
  rings, DPDK sw rings — all are power-of-two rings with producer/consumer
  cursors. learn one, know them all.
- **RSS** (receive-side scaling): the NIC hashes each flow (4-tuple) to one
  of many hardware queues; each queue has its own MSI-X vector. A single
  market-data channel can be **flow-steered** (ntuple rule) to a dedicated
  queue+core. Bad RSS hashing collapses all traffic to one queue — one core
  melts while others idle.
- **Interrupt coalescing** trades latency for CPU: waiting to batch
  interrupts adds µs. Latency shops disable it and poll instead.
- **NUMA**: the NIC is plugged into one socket. DMA can only land in
  NIC-local memory cheaply; a buffer on the far socket costs an extra
  cross-socket hop (~130–200ns vs ~85ns DRAM◊ per access, per line).
  Everything downstream — rings, book, threads — must be **NIC-local**.
- **Hugepages** (2MB/1GB): fewer TLB entries, fewer page walks during the
  hot loop. DPDK makes them mandatory; AF_XDP UMEM benefits identically.

**tickstack:** M3 will use AF_XDP — the UMEM is memory we allocate, mapped
into both kernel and NIC; zero copies after DMA.

**Intuition:** *the fastest interrupt handler is no interrupt handler.* The
race is between the packet hitting RAM and your polling loop's load
instruction seeing it.

## Stage 1 — Noticing: interrupts vs polling

**Kernel path (what we're avoiding):** MSI-X interrupt → IDT → driver ISR →
NAPI poll → softirq (NET_RX) → socket queue → wake syscall → scheduler →
user thread. That's µs of fixed tax◊, two context switches (~1–2µs each◊),
and cache pollution — before any of your code runs.

**Bypass path:** map the queue into userland (AF_XDP/DPDK/ef_vi), spin
polling the completion cursor. Reaction time after DMA: ~100–300ns◊.
Cost: a whole core, burning ~80–120W. This is why venues pin cores and
power them accordingly.

**tickstack:** M3 = AF_XDP + busy-poll, one core per shard. `internals_ok`
runs in the parser thread; the poll loop touches nothing else.

**Intuition:** *latency here isn't computing — it's queueing and waking.*
You pay for how the work is *discovered*, not done.

## Stage 2 — Time: where the nanoseconds come from

- **Hardware timestamps** are stamped at the MAC/PHY — inside the NIC,
  before DMA. Immune to software jitter; read from the NIC's PTP clock
  (PHC) via descriptors (Solarflare/ixgbe expose them per-packet).
- **Software timestamps** are taken in the kernel driver or userland —
  they measure "when the CPU looked", not "when the wire delivered".
- **TSC discipline:** `rdtsc` can execute out of order (use `rdtscp` or an
  lfence fence); TSC runs at a fixed rate on modern CPUs (invariant TSC)
  but must be calibrated against wall time and drifts vs NTP.
- Cross-timestamping: read NIC clock and TSC atomically-ish to keep packet
  timestamps meaningful in TSC-space without syscalls.

**tickstack:** virtio_net exposes no PHC and the guest lacks
`constant_tsc` → kvm-clock. Hence the repo's ground rule: relative A/B
ratios only. A real venue runs bare metal with PHC timestamps end-to-end.

**Intuition:** *on real hardware, "when did it happen" is answered by the
NIC; on a VM, only "in what order" is answerable.*

## Stage 3 — Parse and validate

- The packet sits in cache-cold memory: first field read pulls a 64B line.
  ITCH messages are 19–50B — several fit per line; prefetch the line once.
- Parsing is a length-table switch (compiles to a jump table), one bounds
  check, then unaligned big-endian loads with byte-swap. The hot path is
  branch-poor by construction.
- **Validate before parse:** check the declared length against the type
  table first; in prefix-framed containers this gives deterministic resync.
- **Nuance:** the stock field is 8 raw bytes, not an integer — writing it
  with an integer writer byte-swaps your symbol keys (we hit this in fuzz
  op <200).

**tickstack:** `itch::len_of` switch, zero-copy views over mmap,
`errors == 0` as a hard gate. Measured: 84–133ns/cmd engine-side
(1.7M/s/core worst case, 11.2M/s best case).

**Intuition:** *the decoder's only job is to be boring.* Every clever trick
in a decoder is a bug waiting for a real packet.

## Stage 4 — Sequence and recovery

- Market data arrives as sequenced streams (MoldUDP64: sequence number per
  message per channel). **Gaps are detected before parsing** — never parse
  into garbage.
- Recovery: stop-and-wait vs snapshot (ITCH recovery via 268/269 message
  types). Shops run **dual feeds** (primary/backup) arbitrated by sequence
  number — always take the higher sequence, never rewind.
- This is why the book must be event-sourced: a snapshot re-build must be
  deterministic or your recovery book disagrees with your live book.

**tickstack:** gap = counted error + `truncated`; deterministic replay makes
recovery provable. Full resync is M3 scope.

**Intuition:** *the feed lies sometimes; sequence numbers are how you know
when.*

## Stage 5 — Book build

- Slab + free list for orders: stable int32 indices, no allocation in the
  hot path, no pointer chasing on reuse.
- Ordered level maps per side; intrusive doubly-linked FIFO per level.
  O(1): add-tail, unlink-middle, pop-head. Level aggregates maintained
  incrementally — and **verified**: `internals_ok` checks level totals
  equal Σ FIFO shares (a replace that forgot to decrement leaked +734
  shares onto one level while every fill looked correct).
- **by_id_ ghosts** are the classic slab failure: a stale ref→slot mapping
  makes a cancel hit a foreign order. Canonical (state) checks can't see
  it; `internals_ok` can.
- Sharding by symbol: no locks because there is nothing shared. Crossing
  never spans shards; per-symbol state is provably identical to
  single-engine (per-stock digest maps, fuzz-verified).

**tickstack:** 89.5ns/cmd engine path (post-optimization; 133ns with
unordered_map refs). Optimization lineage: sequential keys poison
identity-mapped hashing (multiply by φ, take high bits); slab packing to
32B; wins on independent hot paths compose super-multiplicatively.

**Intuition:** *the book is two problems — the touch (hot, small, O(1)
everything) and the depth (cold, bulk memory). Optimize them separately.*
Measured: median touch queue = 200 shares / 1 order; p99 = 15 orders.

## Stage 6 — Matching

- **Price-time priority**: cross best price first, FIFO within the level,
  fill at the resting order's price. **Price lock**: a limit only crosses
  levels it actually beats (our first engine AND first oracle both omitted
  this — a BUY@101300 filled a SELL@101400 within 200 fuzz ops).
- **Replace loses priority** (venue rule): cancel + append. It's atomic:
  validate the new leg before touching the original.
- Match numbers ascend per symbol — the trace ids downstream systems
  reconcile on.
- Measured microstructure (R2, full day): orders die by **cancel 81.8%**,
  replacement 14.5%, execution **3.7%**. Median order TTL 1.49s. Median
  touch-level tenure ~115ms. → priority is a perishable asset; the FIFO
  tail ops (p99 = 15 orders) are what need O(1).

**Intuition:** *matching is three lines of code wrapped in ten thousand
lines of not-being-wrong.* The fills are the easy part; the invariant
discipline is the product.

## Stage 7 — Outbound gateway

- OUCH-like events: Accepted precedes Executed; on replace, Canceled(orig)
  precedes the new leg's events; exactly one Rejected with a reason.
- **SPSC rings** between feeder and shard workers: producer-owned and
  consumer-owned cursors on separate cache lines (no false sharing),
  release/acquire ordering (publish data, then flag), monotonic cursors,
  power-of-two mask. 4M-item two-thread integrity test.
- **Locks are avoided, not optimized**: one writer per shard means nothing
  to arbitrate. The sharded fuzzer proves shard ≡ single via per-stock
  digest maps.
- Ref→shard routing is the gateway's routing table (insert on accepted
  Enter/Replace-new; stale entries are safe — the shard's engine is the
  authority). Real gateways expire entries; we keep them (correctness
  first).

**tickstack:** sharded pipeline measured 1.27M cmds/s aggregate on stub
costs — feeder-bound; with real per-command work (decode+book+risk ~600ns)
4 shards absorb 4–6M/s. The architecture proof is the deliverable today.

**Intuition:** *locks manage sharing; sharding removes sharing. The fastest
synchronization primitive is not needing one.*

## Stage 8 — Measurement: the flight recorder

- Canonical serialization + FNV digests: state equality between any two
  implementations (single vs sharded vs oracle) is word-level provable.
- Event sourcing: same log → same digest across passes, processes, and
  cores (verified: `3b35d4c40cc0ea5f`).
- The fuzzer's job is to generate the states you didn't imagine: price
  locks, ghost slots, level-total leaks, and a generator's use-after-swap
  were all caught by *comparing three independent opinions per command*.

**Intuition:** *one implementation is an opinion; three independent ones
are evidence.*

## End-to-end latency budget (illustrative shape, ◊ = indicative)

| Hop | Kernel stack | Kernel bypass (M3) |
|---|---|---|
| NIC DMA → memory | ~100ns | ~100ns |
| Notice (irq+wake vs poll) | 1–5µs+ | ~50–150ns |
| Stack/syscall overhead | 2–5µs | — |
| Parse + validate | 30–130ns | 30–130ns |
| Book update | 90–500ns | 90–500ns |
| Gateway hop (ring) | 100–800ns | 100–800ns |
| **Total wire-to-decision** | **~5–10µs** | **~0.5–1µs** |

Top-tier venues run wire-to-decision in the hundreds of nanoseconds with
hardware timestamps proving it. Our current numbers are the software-side
slice; M3 is the bypass slice.

## Interview-ready one-liners (the soundbites)

- "The packet is in memory before the CPU knows it exists."
- "Latency at this layer is queueing and waking, not computing."
- "The fastest interrupt handler is no interrupt handler."
- "On real hardware the NIC answers *when*; on a VM only *what order*."
- "The decoder's only job is to be boring."
- "The feed lies sometimes; sequence numbers are how you know."
- "The book is two problems: a hot touch and a cold depth."
- "Matching is three lines of code wrapped in ten thousand lines of
  not-being-wrong."
- "Priority is a perishable asset — median tenure 115 milliseconds."
- "Locks manage sharing; sharding removes sharing."
- "One implementation is an opinion; three independent ones are evidence."
