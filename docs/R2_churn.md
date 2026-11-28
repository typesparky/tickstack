# R2 — Top-of-book churn and queue depth on a real Nasdaq ITCH 5.0 day

Measured by `tools/churn.cpp` (binary `itch_churn`) on
`tests/data/sample.itch` (8.66 GB, prefix-framed), full day:

```
/root/tickstack/build/itch_churn /root/tickstack/tests/data/sample.itch
```

## Method

The replay drives `book::Book` through `apply_msg` (same loop as
`run_replay()`) while a lightweight per-symbol top-of-book tracker fed from
the same messages records churn/depth/lifecycle stats:

- **Touch change** — best bid or best ask *price* changes for a symbol,
  including appearing from / vanishing to an empty side. Counted per side;
  a message changing both sides would count twice (in practice it never
  happened: msgs-with-change == per-side total).
- **Depth at touch** — resting size and order count at the best price,
  sampled on every touch change and across all symbols every 4096 messages.
- **Touch lifetime** — feed-time (u48 ns timestamp) delta from when a price
  level became best until it was displaced (or the side vanished).
- **Order lifecycle** — add/replace start to full resolution end. Partial
  cancels (`X`) continue the lifecycle; `D`, fully-filled `E/C`, and the
  replaced ref of `U` end it; `U` also starts a fresh lifecycle for the new
  ref. Timestamps are feed time, not wall clock.
- **Level concentration** — share of total resting size held by the top
  decile of price levels, sampled every 20M messages.

Distributions use deterministic reservoirs (Knuth R, 2^20 kept samples,
fixed seed); mean and max are exact over all samples.

### Parity gates (all passed)

| Gate | Result |
|---|---|
| msgs | 282,229,684 |
| truncated / errors | 0 / 0 |
| live at end (book vs tracker) | 0 == 0 ✓ |
| symbols | 8,841 == 8,841 |
| pinned digest, 20M prefix | `68cbd00e4567c3ca` ✓ (per `research/PLAN.md`; the pin is the *20M*-message prefix — at 2M the digest is `7d28aa90c193b481`, byte-identical to `itch_replay --summary`) |
| tracker-vs-book top-of-book parity | 0 mismatches over 8,840 symbols (20M prefix) |
| runtime / RSS | 1875.7 s, 6.6 µs/msg, peak RSS 3,922,064 KB |

Message mix: A 124,164,371 · F 1,296,379 · E 7,582,422 · C 135,573 ·
X 2,358,032 · D 119,999,061 · U 21,253,951.

## Touch-change rate by hour (UTC)

| UTC hour | msgs | bid best ch | ask best ch | total ch | ch per 1k msgs |
|---|---|---|---|---|---|
| 03 | 237,169 | 0 | 0 | 0 | 0.0 |
| 04 | 1,205,613 | 136,393 | 122,767 | 259,160 | 215.0 |
| 05 | 1,164,899 | 119,315 | 134,836 | 254,151 | 218.2 |
| 06 | 1,011,406 | 110,384 | 117,288 | 227,672 | 225.1 |
| 07 | 1,397,495 | 134,044 | 130,509 | 264,553 | 189.3 |
| 08 | 2,097,665 | 281,328 | 255,613 | 536,941 | 256.0 |
| 09 | 36,898,215 | 2,570,990 | 2,548,529 | 5,119,519 | 138.7 |
| 10 | 47,132,338 | 2,723,379 | 2,679,909 | 5,403,288 | 114.6 |
| 11 | 39,609,080 | 1,916,874 | 1,970,054 | 3,886,928 | 98.1 |
| 12 | 32,178,025 | 1,487,752 | 1,564,649 | 3,052,401 | 94.9 |
| 13 | 29,565,976 | 1,318,933 | 1,369,250 | 2,688,183 | 90.9 |
| 14 | 33,162,458 | 1,500,081 | 1,546,141 | 3,046,222 | 91.9 |
| 15 | 53,140,669 | 2,147,603 | 2,228,084 | 4,375,687 | 82.3 |
| 16 | 2,962,801 | 384,127 | 383,700 | 767,827 | 259.2 |
| 17 | 122,574 | 23,459 | 22,157 | 45,616 | 372.2 |
| 18 | 224,999 | 15,940 | 27,044 | 42,984 | 191.0 |
| 19 | 78,232 | 8,728 | 21,820 | 30,548 | 390.5 |
| 20 | 40,070 | 6,113 | 6,295 | 12,408 | 309.7 |
| **day** | **282,229,684** | **14,885,443** | **15,128,645** | **30,014,088** | **106.3** |

Feed runs 03:02:50–20:05:00 UTC (16:05:00 ET close of post auction; the
sample is EDT, UTC−4). Pre-market (04–08 UTC) churns *per message* harder
than the regular session (215–256 vs 82–139 per 1k) because few quotes
absorb many revisions; the per-1k spikes at 17–20 UTC are the same effect
with closing-auction message volume.

## Queue depth at the touch (resting size / orders at best)

611–612M samples (touch-change events + 4096-message cross-sections).

| stat | bid size | ask size | bid orders | ask orders |
|---|---|---|---|---|
| mean | 1,667.5 | 1,555.2 | 2.28 | 2.16 |
| p10 | 76 | 86 | 1 | 1 |
| p50 | 200 | 200 | 1 | 1 |
| p90 | 1,701 | 2,000 | 4 | 4 |
| p99 | 29,300 | 25,000 | 15 | 15 |
| max | 1,500,999 | 844,741 | 400 | 322 |

The touch is thin and single-order most of the time: median depth is 200
shares standing alone (1 order); p90 is only ~4 orders / ~2k shares. The
means are pulled up by a heavy tail (p99 ~15 orders; max 400 orders at one
price).

## Touch-level lifetime (how long a best price holds)

| stat | bid | ask |
|---|---|---|
| samples | 14,824,185 | 15,084,992 |
| mean | 22.17 s | 22.33 s |
| p10 | 75.2 µs | 79.1 µs |
| p50 | 119.5 ms | 109.0 ms |
| p90 | 19.39 s | 19.78 s |
| p99 | 234.6 s | 226.3 s |
| max | 14.03 h | 16.00 h |

Half of all touch levels are displaced within ~0.11–0.12 s; the p90 is
~20 s. The extreme tail (up to 16 h) is stale far-touch quotes that survive
the whole session once the other side goes empty.

## Order lifecycle (add/replace → full resolution)

| stat | TTL all | executed (E/C) | deleted (D) | replaced (U) |
|---|---|---|---|---|
| ends | 146,714,701 | 5,461,689 | 119,999,061 | 21,253,951 |
| mean | 60.7 s | 134.8 s | 47.0 s | 119.0 s |
| p10 | 503.6 µs | 750.8 µs | 518.1 µs | 391.1 µs |
| p50 | 1.49 s | 7.68 s | 1.48 s | 1.00 s |
| p90 | 65.15 s | 153.1 s | 59.98 s | 78.12 s |
| p99 | 4.24 h | 6.42 h | 6.25 h | 6.09 h |
| max | 16.00 h | 12.12 h | 16.00 h | 7.01 h |

End-state mix: **executed 3.7% · deleted 81.8% · replaced 14.5% ·
cancelled-to-zero 0.0%** (no `X` in this sample ever consumed its remaining
shares; `X` is partial-only here). 5,461,689 executed-ends vs 7,717,995
E/C messages: the rest are partial fills that keep the order alive.
Consistency: ends (146,714,701) = adds (125,460,750) + replace-starts
(21,253,951), and live-at-end = 0.

Executed orders live ~5× longer at the median than deleted ones (7.7 s vs
1.5 s): orders resting at genuinely tradeable prices survive longer and
are the ones that get hit.

## Hot-level concentration

Share of total resting size held by the top decile of price levels,
sampled every 20M messages (14 checkpoints): mean **6.81%**, min 4.98%,
max 7.04%, final 4.98%. Resting size is diffuse across price levels — no
small set of levels hoards the book's size (the *activity* concentration
is at the touch, not the *size*).

## Bottom line for queue-position semantics (M2)

Interpretation, grounded in the measured numbers above:

- **Queue position turns over in ~100 ms.** Median touch-level tenure is
  ~0.11–0.12 s and 106 of every 1,000 messages move a touch. Priority at
  the best price is a sub-second asset: engine or strategy logic that
  treats FIFO rank at the touch as durable is modeling the wrong horizon.
- **The median queue is one order deep.** Median touch depth is 200 shares
  / 1 order; p90 is 4 orders. A new order at the touch is almost always
  alone or near-front; per-level FIFO traversal is cheap (median 1, p99 15
  orders), so O(1) intrusive-queue operations matter mainly for the tail.
- **You die by cancel, not by fill.** 81.8% of orders end deleted, 3.7%
  executed. Queue position mostly determines who *stays* exposed the
  longest (deleted orders' median life 1.5 s) versus who gets hit
  (executed orders' median life 7.7 s). Fill-probability models must
  condition on price relative to the touch — lifetime alone is not fate.
- **Levels are small; displacement cascades fast.** With median 200 shares
  (1 order) at the best and p90 ~2k / 4 orders, even ordinary executions
  can exhaust a touch level outright — and the median 115 ms level
  lifetime shows replacement happens immediately: "second in line"
  routinely becomes "first in line" within a single message or two.
- **Concentration is activity, not size.** Top decile of levels holds only
  ~6.8% of resting size; churn concentrates at the touch (215–390 per 1k
  in pre-market/closing hours). An engine pricing queue-position value
  should treat priority as a fast-decaying option (~100 ms median
  horizon), not as inventory.

## Reproduce

```
cmake --build /root/tickstack/build --target itch_churn
/root/tickstack/build/itch_churn /root/tickstack/tests/data/sample.itch            # full day (digest skipped)
/root/tickstack/build/itch_churn /root/tickstack/tests/data/sample.itch --max-msgs 20000000   # pinned digest + parity
```
