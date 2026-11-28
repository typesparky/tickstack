# Research results: order-book structure shootout

Deterministic autoresearch loop, 2026-11-28. Evaluator: `research/score.sh`
(sha256 `89fbc73b…`, never changed during the run). Score: median warm ns/msg
on the pinned 20M-message prefix of the Nasdaq ITCH 5.0 sample; interleaved
A/B against the `map_uum` control in the same build; guardrails = differential
fuzz (2M ops) + digest equality against the M1-pinned values.

## Outcome

| Metric | M1 baseline | Final (best_pair + H4) | Delta |
|---|---|---|---|
| Pinned 20M prefix (warm) | 1267.52 ns/msg | 580–592 ns/msg | **2.18× faster** |
| Full-day holdout (282M msgs, warm) | 2888.28 ns/msg | 1575.71 ns/msg | **1.83× faster (−45.4%)** |
| Full-day holdout (cold pass) | 3656.20 ns/msg | 2475.30 ns/msg | −32.3% |
| Peak RSS (full-day run) | 4.63 GB | 4.51 GB | −120 MB |
| Correctness | — | — | **digest-identical** on prefix AND full day |

Both full-day passes produce `39b4af6038c240ec` — the exact digest pinned by
M1 before any optimization existed. The winning book replays the entire
trading day to the identical state, 1.83× faster.

## Why this matters (trading translation)

Per-message CPU on the feed path sets symbols-per-core capacity for a ticker
plant. At the final full-day rate, one core sustains ~634K msgs/s (was ~346K)
on the day-average mix, and 2.18× on the open-cross deep-book segments where
capacity actually binds. Same feed = half the stripes; same stripes = 2×
burst headroom at the open — which is where missed quotes become missed
fills.

## Ledger (research/agy_runs.jsonl has full records)

| # | Hypothesis | Ratio (within-run) | Decision |
|---|---|---|---|
| 0 | Baseline map_uum at `2310ea1` | 1.0034 (sanity) | measured |
| H1 | Template extraction of level/ref policies | 1.0061 | kept (enablement) |
| H2 | Open-addressing ref index, identity-mapped keys | **2.2578** | **reverted (2.26× slower)** |
| H2b | Same + multiplicative key mixing (ref·φ) | 0.7358 | kept (+26.4%) |
| H3 | Mixed-hash level index, sorted-on-demand canonical | 0.6885 | kept (+31.2%) |
| H6 | Composition H2b+H3 | 0.4376 | kept (−56.2%, super-multiplicative) |
| H4 | Order slab 40→32 B (sym u16, guarded cap) | — (shared body) | kept: cross-time −4.7%, RSS −13 MB |
| H5 | Hashed symbol interning | 1.007 | **reverted (within noise)** |

## The two lessons worth keeping

1. **Sequential keys + power-of-two linear probing = poison.** Nasdaq order
   refs ascend all day; identity mapping put every new ref adjacent to the
   last, building long probe clusters that backward-shift deletion then
   walked ~120M times. One multiply (`ref · 2^64/φ`, take high bits) turned a
   2.26× *loss* into a 26% *win*. Any keyed structure on market data needs
   this; hash the key before you hash the table.
2. **Wins on different hot paths compose super-multiplicatively** (measured
   0.4376 vs 0.507 predicted): shrinking both structures improves locality
   for both at once. The ref index (54% of messages) and the level index
   (44%) were independent bottlenecks; removing both removed most of the
   wall.

## Verification of the final configuration

- Digest equality with M1 pins: 20M prefix (`68cbd00e…`) ✓, full day
  (`39b4af6038…`) ✓.
- Differential fuzz on `best_pair` itself: 2 × 10,000,000 ops (seeds
  5EED/DEADBEEF) vs the naive reference model — zero divergences, per-seed
  final digests byte-identical to the baseline's.
- Golden regression (`tick_golden`): PASS.
- `tick_fuzz` now accepts a variant argument, so every future structure
  change is differentially verifiable, not just digest-checked.

## Methodology notes

- Interleaved A/B against an in-run control absorbed ±4% host drift (shared
  vCPU); keep decisions used within-run ratio, shared-body changes (H4/H5)
  decided cross-time against the previous kept score and are flagged in the
  ledger.
- The full 282M-message day was never touched during the loop — used exactly
  once, at the end, as the holdout.
- Budget: ~8 iterations, each one hypothesis, each scored by the fixed
  evaluator; two falsifications (H2, H5) reverted cleanly.

## Where the remaining time goes

Warm full-day pass is now 1575 ns/msg. The residual profile is dominated by
cache misses on the 14M-order/day churn through the slab (free-list reuse is
random after the open) and the canonical/digest walk at close. Those are M2+
targets, not this loop.
