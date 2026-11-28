#!/usr/bin/env bash
# tickstack book-structure evaluator v1 — DO NOT EDIT during a research run.
# Re-version (score_v2.sh) instead; see research/PLAN.md.
#
# score = median warm ns/msg of $VARIANT (default map_uum) on the pinned
# 20M-message prefix of the Nasdaq sample, interleaved A/B (3 rounds) against
# $CONTROL_VARIANT (default map_uum = baseline policies) built from the same
# tree. Guardrails: differential fuzz (2M ops, seed 5EED) must pass; the
# digest on the real prefix must equal the M1-pinned value.
set -euo pipefail
cd /root/tickstack
VARIANT="${VARIANT:-map_uum}"
CONTROL="${CONTROL_VARIANT:-map_uum}"
EXPECT=68cbd00e4567c3ca

ninja -C build >/dev/null 2>&1
FUZZ=$(./build/tick_fuzz 2000000 5EED)
case "$FUZZ" in *"fuzz PASS"*) fuzz=true;; *) fuzz=false;; esac
if [ "$fuzz" != true ]; then
  echo '{"score":null,"fuzz_ok":false}'
  exit 3
fi

CONTROL="$CONTROL" VARIANT="$VARIANT" EXPECT="$EXPECT" python3 - <<'PY'
import json
import os
import statistics
import subprocess

cvar, var, expect = os.environ["CONTROL"], os.environ["VARIANT"], os.environ["EXPECT"]


def run(v):
    out = subprocess.run(
        ["./build/book_bench", "tests/data/sample.itch",
         "--max-msgs", "20000000", "--variant", v, "--warm-passes", "1"],
        capture_output=True, text=True, check=True).stdout
    return [json.loads(l) for l in out.splitlines() if l.startswith("{")]


rows_c, rows_v = [], []
for _ in range(3):
    rows_c += [r for r in run(cvar) if r["pass"] == "warm"]
    rows_v += [r for r in run(var) if r["pass"] == "warm"]

c = statistics.median([r["ns_per_msg"] for r in rows_c])
s = statistics.median([r["ns_per_msg"] for r in rows_v])
digests = {r["digest"] for r in rows_v + rows_c}
digest_ok = digests == {expect}
rss = max(r["rss_max_kb"] for r in rows_v)
print(json.dumps({
    "score": round(s, 2), "n": len(rows_v), "control": round(c, 2),
    "ratio": round(s / c, 4), "variant": var, "rss_max_kb": rss,
    "digest_ok": digest_ok, "fuzz_ok": True,
}))
raise SystemExit(0 if digest_ok else 4)
PY
