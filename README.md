# tickstack

An end-to-end, low-latency market-data and order-path stack with the measurement
tooling most hobby HFT repos skip: kernel-bypass data plane, ITCH feed handler,
incremental order book, deterministic matching engine, OUCH-like gateway, an
eBPF flight recorder, and a replay/latency harness with perf-regression gates.

Non-goals: real money, remote venue connectivity, absolute-latency claims from
a shared VPS.

## Environment (probed 2026-11-28, host `clawdbot`)

| Fact | Value | Consequence |
|---|---|---|
| OS / kernel | Ubuntu 24.04, 6.8.0-147-generic | modern eBPF, BTF present → CO-RE, no kernel headers |
| Virtualization | KVM guest, 4 shared EPYC vCPU, 7.8 GB | no CPU isolation; noisy-neighbor jitter in every number |
| NIC | virtio_net | native XDP supported; **no** hardware timestamps |
| Guest TSC flags | no `constant_tsc` / `nonstop_tsc` | kvm-clock; absolute p50/p99 are not trustworthy |
| Ground rule | same-box, same-boot, interleaved A/B runs | all latency claims are **relative**, never absolute |

## Architecture

```mermaid
flowchart LR
    CAP[ITCH capture<br>pcap / Nasdaq sample] --> REPLAY[Replay harness<br>Nx wall-clock emulation]
    REPLAY --> NIC[AF_XDP<br>UMEM zero-copy ring]
    NIC -- packet --> XDP[XDP program<br>early parse/filter/drop<br>rx timestamp]
    XDP -- zero-copy --> FH[Feed handler<br>ITCH 5.0 parser]
    FH --> BOOK[Incremental book<br>L3 → L2 aggregate]
    BOOK --> OUT[L2 diff publisher]
    GW[Order gateway<br>OUCH-like + risk checks] --> ENG[Matching engine<br>event-sourced, deterministic]
    ENG --> FILLS[Fills] --> GW
    XDP & FH & ENG -. events .-> REC[eBPF flight recorder<br>kprobes + ring buffer]
    REC --> RECUI[Timeline reconstruction<br>per-packet latency breakdown]
    REPLAY & FH & ENG --> HIST[Histograms +<br>perf CI gate]
```

## Components

- `bpf/` — restricted-C kernel programs, CO-RE via vmlinux BTF:
  - XDP receiver: early bounds-checked parse, junk filter, RX timestamp,
    steering into an AF_XDP socket.
  - Flight recorder: kprobes/tracepoints (softirq → syscall → userspace wake)
    into a BPF ring buffer; userspace correlator joins them into a per-packet
    timeline.
- `src/xsnap/` — AF_XDP UMEM management, SPSC rings, busy-poll receive loop.
- `src/itch/` — bounds-checked zero-copy ITCH 5.0 views, incremental order
  book with full depth, L2 aggregation, deterministic replay-from-log.
- `src/match/` — single-writer event-sourced matching engine, OUCH-like
  session gateway (new-order/cancel/replace), fat-finger and position-limit
  risk checks, hash-chained snapshots.
- `src/recorder/` — userspace side of the flight recorder.
- `tools/` — capture replay at Nx speed, HDR/DSA histograms, coordinated-
  omission-aware request/response timing, perf-regression gate.
- `tests/` — golden-file tests vs Nasdaq sample data, differential fuzzing
  against a naive reference model, chaos injection (drop/reorder/duplicate),
  cross-run determinism checks.

## Verification

1. **Golden files**: Nasdaq TotalView-ITCH sample → expected book snapshots,
   byte-exact regressions.
2. **Differential fuzz**: randomized op streams, naive reference model vs real
   book/engine; divergence = failing case, minimized and pinned.
3. **Determinism**: same event log → identical state hash across runs and CPU
   cores (engine is single-writer, event-sourced; no wall-clock in the path).
4. **Chaos**: drop/reorder/duplicate injection in replay; stack must detect and
   recover via sequence gaps / snapshot resync.
5. **Perf gate (M4)**: interleaved A/B benchmark runs, DSA histogram p99.9,
   gate fails CI on regression beyond noise floor measured on this box.

## Milestones

| M | Scope | Acceptance |
|---|---|---|
| M0 | Repo, toolchain, capability audit | this file; clang/libbpf/cmake/ninja installed; XDP+BTF verified on eth0 |
| M1 | ITCH 5.0 codec + incremental book + replay harness | golden tests pass on Nasdaq sample; differential fuzz ≥ 1e7 ops, zero divergences; measured msgs/s/core documented |
| M2 | Matching engine + OUCH-like gateway | determinism: identical state hash across 3 runs/cores; fills verified against reference model; throughput measured + published |
| M3 | XDP receiver + eBPF timestamps + flight recorder | per-packet kernel→userspace timeline reconstructed; bypass vs kernel-stack UDP path compared same-box |
| M4 | Perf CI gate + methodology writeup | gate demonstrably fails on injected regression; writeup with full methodology |

## Repo layout

```
bpf/           XDP + kprobe programs (restricted C, CO-RE)
src/xsnap/     AF_XDP + rings + busy-poll loop
src/itch/      parser + book
src/match/     engine + gateway
src/recorder/  flight recorder userspace
tools/         replay, histograms, perf gate
tests/         golden files, fuzz, reference model, chaos
docs/          methodology, writeup
third_party/   fetched sample data (never committed)
```

## Data source

Nasdaq TotalView-ITCH 5.0 sample files (free, public, binary, deterministic —
fixed anchor for tests and perf runs). Fetched by script into
`third_party/nasdaq/`; never committed.
