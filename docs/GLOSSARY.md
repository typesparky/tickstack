# GLOSSARY — every acronym and term used in this repo, in plain language

Grouped by domain. Cross-references point to the doc where we use it
deeper (SPEC.md, PIPELINE.md, M2.md, R2_churn.md).

---

## Networking & NIC hardware

| Term | Expansion | Plain meaning |
|---|---|---|
| NIC | Network Interface Card | the chip/card that speaks Ethernet; our M3 stage-0 actor |
| PHY | Physical layer device | the chip that literally puts bits on the wire (electrically/optically) |
| MAC | Media Access Control | the layer that frames packets (addresses, CRC); hardware timestamps are taken here |
| DMA | Direct Memory Access | the NIC writes packets into RAM itself — no CPU involved |
| RX / TX | Receive / Transmit | directions of packet flow (RX rings feed us; TX rings take orders out) |
| Descriptor ring | — (term) | a pre-allocated circular buffer of packet slots the NIC fills; the universal shape of this field |
| RSS | Receive-Side Scaling | NIC spreads flows across multiple hardware queues by hash — *not* related to the RSS you read news with |
| MSI-X | Message Signaled Interrupts (extended) | how the NIC raises an interrupt pinned to a specific CPU core |
| IRQ / ISR | Interrupt Request / Interrupt Service Routine | the interrupt signal / the handler that runs when it fires |
| NAPI | New API (Linux kernel) | kernel mechanism: interrupt once, then poll the ring in a loop |
| Flow steering / ntuple | — (term) | NIC rules that send a specific flow (e.g. one UDP port) to one dedicated queue+core |
| PCIe | Peripheral Component Interconnect Express | the bus the NIC sits on; DMA rides over it (~100ns-ish to RAM) |
| Kernel bypass | — (term) | skipping the kernel network stack entirely; userland talks to the NIC (or its memory) directly |

## CPU, memory & timing

| Term | Expansion | Plain meaning |
|---|---|---|
| CPU | Central Processing Unit | the processor; ours: shared AMD EPYC vCPUs on a VM |
| NUMA | Non-Uniform Memory Access | some RAM is "local" to a socket (~85ns) and some is across the socket (~130–200ns); NIC-local memory is a latency requirement |
| DRAM / RAM | Dynamic Random Access Memory | main memory; a cache miss to DRAM is ~70–100ns local |
| TLB | Translation Lookaside Buffer | CPU cache for virtual→physical page translations; hugepages reduce misses |
| Hugepages | — (term) | 2MB/1GB memory pages instead of 4KB — fewer TLB misses in hot loops |
| TSC | Time Stamp Counter | a CPU register counting cycles; `rdtsc`/`rdtscp` read it — the raw material of low-latency timing |
| constant/nonstop TSC | — (CPU flags) | TSC ticks at a fixed rate and never stops — our VM lacks both, hence kvm-clock |
| kvm-clock | — (term) | paravirtual clock for KVM guests — coarse; the reason our latency claims are relative-only |
| PTP | Precision Time Protocol | network time sync to sub-microsecond; feeds NIC clocks |
| PHC | PTP Hardware Clock | the NIC's own clock that hardware timestamps come from — virtio_net has none |
| NTP | Network Time Protocol | ordinary time sync (millisecond-class) |
| IBPB | Indirect Branch Prediction Barrier | a Spectre-mitigation CPU feature (appears in our `cpuinfo` line) |
| QPI / UPI | QuickPath / Ultra Path Interconnect | the bus between CPU sockets — a "far NUMA" hop rides this |

## Kernel, virtualization & eBPF

| Term | Expansion | Plain meaning |
|---|---|---|
| eBPF | extended Berkeley Packet Filter | sandboxed programs that run inside the kernel — our M3 flight recorder |
| XDP | eXpress Data Path | eBPF hooks at the earliest point of packet processing (even before the kernel allocates a socket buffer) |
| AF_XDP | Address Family XDP | a socket type that hands raw packets to userland with zero copies — our M3 bypass mechanism |
| UMEM | User Memory (AF_XDP term) | one big memory region both kernel and userland can see — packets land there directly |
| skb | Socket Buffer | the kernel's per-packet structure — heavyweight; bypass exists to avoid it |
| BTF | BPF Type Format | kernel type metadata in `/sys/kernel/btf/vmlinux` — lets eBPF tools adapt to any kernel without headers |
| CO-RE | Compile Once, Run Everywhere | the eBPF technique that uses BTF so one binary works across kernel versions |
| kprobe | Kernel Probe | eBPF/trace mechanism to hook almost any kernel function (our flight recorder's sensor) |
| KVM | Kernel-based Virtual Machine | the hypervisor type — our server is a KVM guest on a budget VPS provider |
| mmap | Memory Map (syscall) | maps a file/device directly into your address space — how we replay 8.66GB without copying |
| vCPU | Virtual CPU | a slice of a physical core handed to the VM; ours are shared with other tenants |

## Market data & protocols

| Term | Expansion | Plain meaning |
|---|---|---|
| ITCH | Nasdaq TotalView-ITCH | Nasdaq's binary market-data protocol: every order event, one fixed-size message each |
| OUCH | Nasdaq's order-entry protocol | the binary protocol for submitting orders (ours is OUCH-like) |
| MoldUDP64 | — (Nasdaq transport) | the sequenced multicast transport ITCH rides on; carries per-message sequence numbers (gap detection) |
| TotalView | — (product name) | Nasdaq's deepest market-data product (full order detail, level 3) |
| L1 / L2 / L3 (market data) | Level 1/2/3 | L1 = top-of-book quotes+trades; L2 = aggregated depth by price; L3 = every individual order (ITCH is L3). ⚠ also means CPU cache levels — context decides |
| FIX | Financial Information eXchange | the text-based industry protocol (we chose binary OUCH-like for speed) |
| FIFO | First In, First Out | queue order — in a price level, earlier orders fill first (priority) |
| Gap | — (term) | a missing sequence number — the feed lied; recovery needed |
| Snapshot | — (term) | full current book state (vs incremental events); used to recover after a gap |
| Top of book / touch | — (term) | the best bid and best ask — where 95%+ of the action is |

## Matching engine & order handling

| Term | Engine | matching orders per venue rules |
|---|---|---|
| Order book | — (term) | the data structure of all resting orders per symbol, organized by price and time |
| Price-time priority | — (rule) | best price first, then whoever arrived first — our FIFO discipline |
| Price lock | — (term) | a limit only crosses prices it actually beats (ours was missing at first — fuzz-caught) |
| Resting order | — (term) | an order sitting in the book waiting to fill |
| Marketable order | — (term) | a limit priced so aggressively it crosses immediately |
| Replace | — (venue action) | cancel + new order as one operation; **loses priority** (goes to the back) |
| Match number | — (venue field) | ascending id per fill — the trace id downstream systems reconcile on |
| Self-trade prevention | — (venue feature) | venue rules stopping your own orders from crossing each other (not implemented — one venue account) |
| Fill / execution | — (term) | part or all of an order actually trading |

## Concurrency & data structures

| Term | Expansion | Plain meaning |
|---|---|---|
| SPSC / MPSC / MPMC | Single/Multi-Producer, Single/Multi-Consumer | ring-buffer topologies; ours is SPSC (one feeder → one shard worker) |
| Lock-free | — (term) | threads make progress without blocking each other (our ring: atomics only) |
| Wait-free | — (term) | stronger: every thread finishes in bounded steps |
| Acquire / Release | — (memory orderings) | atomic ordering semantics: release publishes ("data is ready"), acquire observes it |
| Cache line | — (term) | 64 bytes — the unit CPUs move between memory and cache; two threads writing one line = false sharing |
| False sharing | — (term) | performance bug: two variables on the same cache line used by different cores; our ring cursors are padded to separate lines |
| Slab + free list | — (term) | fixed-size array of objects + a list of free indices — allocation is an index pop, no malloc in the hot path |
| Intrusive list | — (term) | linked list whose links live inside the objects themselves — no extra allocation, O(1) unlink |
| Most vexing parse | — (C++ term) | `std::vector<T> v(size_t(n));` declares a FUNCTION, not a vector — bit us twice |
| MVP-not | Most Vexing Parse avoidance | use `static_cast<size_t>(n)` or braces to defeat it |

## Measurement & performance

| Term | Expansion | Plain meaning |
|---|---|---|
| ns/msg | nanoseconds per message | our core cost metric — lower is better |
| A/B interleaved | — (method) | run baseline and candidate alternately in the same session so host noise cancels |
| Warm/cold pass | — (terms) | data already in CPU cache/page cache (warm) vs read from disk (cold) — differs by 18× on our workload |
| Page fault | — (kernel event) | CPU touches memory not yet mapped in — stalls while the kernel fetches it |
| Coordinated omission | — (term) | measurement sin: the system stalls your own probe, hiding the stalls you meant to measure |
| HDR histogram | High-Dynamic-Range histogram | percentile storage that never loses a tail |
| DSA histogram | Dynamic Sparse Array histogram | memory-bounded percentile scheme (our M4 plan) |
| Digest | — (term) | a hash of full internal state — two implementations match iff digests match |
| Event sourcing | — (term) | state = pure function of an ordered event log — replay reproduces it exactly |
| Oracle | — (testing term) | an independent second implementation used as ground truth |
| Golden file | — (testing term) | pinned expected output, byte-compared every run |
| CI | Continuous Integration | automated build+test on every change (our M4 perf gate) |
| Wire-to-decision | — (term) | latency from packet arriving at the NIC to your order decision leaving |

## Everyday shorthand (used in docs/commands)

SSH (encrypted remote shell) · YAML/JSON (config/data formats) · mmap (§ kernel) · CLI (command-line interface) · API (application programming interface) · UI (user interface) · HTTP/HTTPS (web protocols) · RSS feed (⚠ unrelated to Receive-Side Scaling — context decides) · RAM (§ DRAM) · UTC (Coordinated Universal Time — ITCH timestamps are ns since midnight UTC) · EDT (US Eastern Daylight Time — the sample day's local time) · GB/MB/KB (giga/mega/kilobytes) · ns/µs/ms (nano/micro/millisecond)

## Non-acronym jargon worth knowing

| Term | Plain meaning |
|---|---|
| Ticker plant | the institutional system that ingests raw feeds, builds books, and redistributes normalized data — our analog |
| Feed handler | the component that speaks one venue's wire protocol and emits parsed events — our codec + parser |
| Gateway | the component clients send orders through — our OUCH-like layer |
| Book builder | the component that turns feed events into the order book — our `book.hpp` |
| Slab / arena | pre-allocated object pools — allocation without malloc |
| Dangling reference | a reference/pointer to something freed or moved away — our swap-pop generator bug |
| Ghost entry | a mapping (id→slot) pointing at the wrong object — canonical can't see it, `internals_ok` can |
| Busy-poll / spin-wait | looping on a check instead of sleeping — burns a core, buys nanoseconds |
| Pinning / affinity | locking a thread (or IRQ) to a specific core |
| Backpressure | downstream being slower than upstream — rings full, feeds pause |
| Wire-to-decision | full latency from packet arrival to order decision |
| Zero-copy | data never copied between buffers — the NIC's memory IS your buffer |
| Touch / top of book | best bid + best ask |
| Depth | resting liquidity beyond the touch |
| Sequence gap | missing message number — feed loss detected |
| Poison / garbage state | data corrupted by treating wrong bytes as valid (why we gate on `errors == 0`) |
