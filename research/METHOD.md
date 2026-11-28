# METHOD.md — the gated optimization loop

How `research/` works: a scripted optimization protocol in which a fixed,
deterministic evaluator decides every promotion, and nothing else does.
This document specifies the protocol so a third party can reproduce any
result in the ledger from committed artifacts alone.

---

Called the **auto-research loop** in the README; the precise name is the gated optimization loop.

## 1. Why structure is the deliverable

"I made it faster" is unfalsifiable. This loop makes three claims
independent of who ran it:

1. **The metric was measured by an unchanging judge** — a versioned,
   hashed script no one edited during the run.
2. **The faster code is behavior-identical** — every promoted change
   reproduces a pinned state digest exactly.
3. **The decision rule was pre-registered** — promotion thresholds and
   stop conditions were written down before the first hypothesis.

That combination is the same discipline as an institutional
performance-regression gate, applied to research.

## 2. The five components

### 2.1 Pinned workload (frozen input)

A 20M-message prefix of a real Nasdaq TotalView-ITCH day (8.66 GB full
file). Frozen before the first hypothesis; never regenerated or extended
during a run. The full 282M-message day exists as a **holdout** — used
exactly once, after the loop closed, for the final result. Tuning on the
holdout would be the classic self-benchmark sin.

### 2.2 Frozen control build

The pre-loop binary is kept and measured against in every evaluation. It
exists to separate two things people constantly conflate:

- "the code got better"
- "the machine got quieter"

A shared virtual CPU drifts several percent between runs. Only a
back-to-back comparison of variant against control, inside the same
evaluation, cancels that drift.

### 2.3 The deterministic evaluator (`score.sh`)

Versioned, SHA-256-hashed, never edited mid-run (changed requirements →
new version, new hash, new baseline). Per invocation it:

1. rebuilds candidate and control from the same commit,
2. runs the correctness guardrail (differential fuzz vs the spec oracle),
3. measures candidate and control interleaved — 3 rounds, medians —
   on the pinned workload,
4. emits one JSON verdict: `{score, ratio, control, digest_ok, fuzz_ok}`.

The script neither knows nor cares what the hypothesis was.

### 2.4 The correctness gate (two-key promotion)

A speedup alone promotes nothing. Promotion requires BOTH:

- `ratio` improved beyond the measured noise floor, AND
- `digest_ok` — the variant reproduces, byte-exact, the state digest the
  baseline produces on the pinned workload (plus fuzz passing).

"Fast but different" is a failure, not a tradeoff. This is the property
institutional perf gates enforce: speedups that change behavior are
unshippable.

### 2.5 The append-only ledger (`agy_runs.jsonl`)

Every iteration appends one record: timestamp, hypothesis, exact change,
score, baseline, kept true/false, notes. Failures are recorded as
prominently as wins. The ledger is the experiment log — re-reading it is
how the next hypothesis gets chosen, and it is why "we found 2.18×" is
reproducible from artifacts rather than memory.

## 3. The iteration protocol

Per iteration, in order:

1. Read the previous result.
2. State **one hypothesis** and its mechanism (what should move the
   metric, and who pays the cost).
3. Make the **smallest change** that tests only that hypothesis.
4. Run the evaluator. Decide by the calculus in §4.
5. Append the ledger record. Revert if not kept.
6. Repeat or stop (§5).

One hypothesis per iteration is a hard rule. Parameter sweeps and
"several improvements at once" make attribution impossible and are how
false speedups survive.

## 4. The decision calculus

- Cross-run drift on shared infrastructure was **measured first**
  (control shifted +3.6% between runs). Therefore: promotion is decided
  by the **within-run ratio** (variant vs control measured interleaved in
  the same evaluation), which cancels host drift by construction.
- Noise floor ≈ 4%. Keep requires ratio ≤ 0.96 (or a consistent
  improvement across all rounds).
- **Shared-body exception**: changes that mutate the control itself
  (e.g. a struct layout shared by both configurations) are invisible to
  within-run A/B. Those are decided cross-time against the previous kept
  score, and the ledger flags them explicitly.
- Reverts are real reverts: the tree goes back to the last kept state
  before the next iteration.

## 5. Stop conditions (pre-registered)

- Two consecutive non-improving iterations.
- Hypothesis list exhausted.
- Guardrail failure that survives one retry — and only if the retry
  reason is infrastructural (e.g. transient build failure), never
  correctness.

Pre-registering stop conditions prevents the "just one more tweak"
spiral that turns measurement into fishing.

## 6. What the loop caught (evidence)

| Iter | Hypothesis | Ratio | Outcome |
|---|---|---|---|
| H1 | Extract index policies behind interfaces | 1.0061 | kept (enablement) |
| H2 | Open addressing, identity-mapped keys | **2.2578** | **falsified — sequential Nasdaq order refs cluster in power-of-two linear probing; reverted** |
| H2b | Same table + multiplicative key mixing | 0.7358 | kept |
| H3 | Mixed-hash level index | 0.6885 | kept |
| H6 | Compose H2b + H3 | 0.4376 | kept (super-multiplicative) |
| H4 | Pack order slab 40→32 B | — | kept (cross-time −4.7%, decided under the shared-body rule) |
| H5 | Hashed symbol interning | 1.007 | falsified (within noise) → stop |

Net: **1267.5 → 585 ns/msg (2.18×)**, state digest identical to the
pre-loop baseline. Note the two falsifications: the loop's value is not
only finding wins — it is *proving the misses* cheaply and reverting them
with evidence.

## 7. Boundary between the two mechanisms

The gated loop optimizes **speed**. It cannot judge **correctness** —
that is the separate differential-fuzz harness (spec-written oracle vs
implementation, per-command outcome equality, internal invariants). The
two interlock: the loop's promotion gate *consumes* the fuzz harness's
verdict. Speed without its gate is not a result.

## 8. Reproducibility

A third party can reproduce every claim: check out any ledger entry's
tree, run the hashed evaluator, get the same ratio modulo host noise.
The holdout day is described but its result is only claimed in the final
writeup.

## 9. Generalization

Nothing here is market-data-specific. The protocol applies to any system
with a deterministic metric: throughput, tail latency, model loss,
compile time, binary size. The three requirements are: a pinned input,
a frozen control, and a judge that cannot be edited mid-run.
