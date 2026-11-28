# Research: order-book structure shootout (deterministic autoresearch)

Follows `deterministic-autoresearch` skill discipline. This file records the
required inputs BEFORE iteration 1.

## Fixed evaluator

- **score_command**: `./research/score.sh` (sha256 logged below; never edited
  mid-run — re-version instead).
- **What it does**: rebuilds the tree, runs the differential fuzz guardrail
  (2M ops, seed 5EED), then measures the CURRENT `./build/book_bench` against
  the FROZEN control binary (`research/control/bench_control`, built from
  pre-refactor code) on the pinned 20M-message prefix of the Nasdaq sample.
  Interleaved A/B, 3 rounds, medians. Emits one JSON object:
  `{score, n, control, ratio, rss_max_kb, digest_ok, fuzz_ok, digests}`.
- **direction**: minimize `score` (median warm ns/msg).
- **Correctness anchor (external ground truth)**: variant digest on the real
  20M-message prefix must equal `68cbd00e4567c3ca` (the value pinned by
  M1's golden pipeline from the baseline implementation). A faster variant
  with any other digest is a FAILURE, not a win.
- **Guardrails**: fuzz PASS, digest_ok, build success, evaluator unchanged.

## Baseline

To be measured by `score.sh` before iteration 1 (control == variant binary at
that moment, so `ratio` must read ~1.0).

## Hypotheses (one per iteration)

| # | Hypothesis | Mechanism |
|---|---|---|
| H1 | Template extraction of the book (policies for level index + ref index), baseline policies first | expected score-neutral; enables the rest; verifies harness |
| H2 | Order-ref index (ref→slot) as open-addressing linear-probe table (backward-shift deletion) | E/X/D/C/U ≈ 53.7% of messages do a ref lookup; unordered_map costs a pointer-chase + allocator traffic per op; one contiguous probe array should cut it |
| H3 | Price-level index as open-addressing hash (global 128-bit key sym‖price per side), ordered traversal only on demand (canonical sorts) | A = 124M msgs (44%) each do a level find-or-create; red-black tree walk is O(log L) pointer-chasing |
| H4 | Pack Order slab entry 40→32 B (sym u16, side folded into padding) | denser slab → better cache residency at 1.7M live orders |

## Stop conditions

Score flat for two consecutive iterations, all hypotheses exhausted, or a
guardrail failure that survives one retry (retry only on infra flake, e.g.
transient build failure — never on a correctness failure).

## Protocol notes

- Same box, same prefix, interleaved A/B against frozen control — absorbs
  noisy-neighbor drift; `ratio` is the decision metric, `score` the reported one.
- Keep = ratio improves AND guardrails pass. Revert otherwise. Every decision
  appended to `research/agy_runs.jsonl`.
- Never tune on anything but the pinned 20M prefix; the full 282M day is the
  untouched holdout for the final writeup only.
