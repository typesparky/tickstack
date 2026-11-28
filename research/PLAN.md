# Research: order-book structure shootout (deterministic autoresearch)

Follows `deterministic-autoresearch` skill discipline. This file records the
required inputs BEFORE iteration 1.

## Fixed evaluator

- **score_command**: `./research/score.sh` (sha256 logged below; never edited
  mid-run — re-version instead).
- **What it does**: rebuilds the tree, runs the differential fuzz guardrail
  (2M ops, seed 5EED), then measures `$VARIANT` (default `map_uum`) against
  `$CONTROL_VARIANT` (default `map_uum` = M1 baseline policies) on the pinned
  20M-message prefix of the Nasdaq sample. Interleaved A/B, 3 rounds, medians,
  both from the same build (so the virtual-dispatch overhead in the bench
  adapter is identical for all variants). Emits one JSON object:
  `{score, n, control, ratio, rss_max_kb, digest_ok, fuzz_ok}`.
- **direction**: minimize `ratio` (variant vs control within the same run) and
  `score` (median warm ns/msg).
- **Correctness anchor (external ground truth)**: every variant's digest on
  the real 20M-message prefix must equal `68cbd00e4567c3ca` (the value pinned
  by M1's golden pipeline from the baseline implementation). A faster variant
  with any other digest is a FAILURE, not a win.
- **Guardrails**: fuzz PASS, digest_ok, build success, evaluator unchanged.

## Baseline (iteration 0, measured)

- score 1267.52 ns/msg warm median (20M prefix, book grows to 1.7M live
  orders at the open), control ratio 1.0034 (sanity), digest_ok, fuzz_ok,
  RSS 914 MB. Evaluator sha256
  `89fbc73b0f6c8417412cf3cfe7109031812694504b0701dcb009da2244e06ec9`.

## Decision rule (set after observing inter-run drift)

Cross-time control drift measured +3.6% between iteration 0 and H1 runs
(shared vCPU neighbor noise). Therefore: **keep/revert decisions use the
within-run `ratio` (variant vs control measured interleaved in the same
score run)**. Noise floor ≈ 4%; keep only on ratio ≤ 0.96 or a consistent
drop across the 3 rounds. `score` is reported for continuity only.

## Hypotheses (one per iteration)

| # | Hypothesis | Mechanism | Status |
|---|---|---|---|
| H1 | Template extraction of level/ref index policies | enablement, expected neutral | ✅ kept: within-run ratio 1.0061, digest_ok |
| H2 | Order-ref index as open-addressing linear-probe (identity-mapped keys) | same as H2b but without key mixing | ❌ falsified: ratio 2.2578 — sequential Nasdaq refs cluster in power-of-2 linear probing; reverted |
| H2b | Same table with multiplicative key mixing (ref·φ high bits) | mixing scatters sequential keys | ✅ kept: ratio 0.7358 |
| H3 | Price-level index as open-addressing hash, mixed keys, sorted-on-demand canonical | A = 124M msgs (44%) each do a level find-or-create; red-black tree walk is O(log L) pointer-chasing | ✅ kept: ratio 0.6885 |
| H6 | Composition of H2b + H3 | wins should stack | ✅ kept: ratio 0.4376 (super-multiplicative) |
| H4 | Pack Order slab entry 40→32 B (sym u16, guarded cap) | denser slab → better cache residency at 1.7M live orders | ✅ kept: cross-time −4.7% + RSS −13 MB (decided cross-time: shared-body change) |
| H5 | Symbol interning via hash + sorted-on-demand keys | every add interns its symbol | ❌ falsified: +0.7% (within noise) at 8,841 symbols; reverted |

**Stop condition met** after H5: two consecutive non-improving iterations.
Final kept configuration: best_pair (HashLevelIdx + OpenRefMixIdx) + packed
Order = **~580-592 ns/msg vs 1267.52 baseline on the pinned prefix (2.18×)**,
digest-identical to M1, differential fuzz clean on the winning variant.

## Bottom-line framing (project constraint)

This is a small institutional ticker-plant feed handler. Per-message CPU on
the hot path sets symbols-per-core capacity, burst headroom (dropped/late
quotes at the open are missed fills), and infra cost. The full 282M-message
day is the untouched holdout for the final writeup only — never tuned on.

## Stop conditions

Score flat (within-run ratio ≥ 0.96) for two consecutive iterations, all
hypotheses exhausted, or a guardrail failure that survives one retry (retry
only on infra flake — never on a correctness failure).

## Ledger

`research/agy_runs.jsonl` — one record per iteration: hypothesis, change,
score, baseline, kept, notes.
