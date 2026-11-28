#!/usr/bin/env bash
# Fetch the free Nasdaq TotalView-ITCH 5.0 sample (one trading day, raw
# concatenated binary messages, gzip). Deterministic anchor for goldens.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
DIR="$ROOT/tests/data"
mkdir -p "$DIR"

URLS=(
  "https://emi.nasdaq.com/ITCH/Nasdaq%20ITCH/07302019.NASDAQ_ITCH50.gz"
  "ftp://emi.nasdaq.com/ITCH/Nasdaq%20ITCH/07302019.NASDAQ_ITCH50.gz"
)

ok=""
for u in "${URLS[@]}"; do
  echo "trying $u"
  if curl -fsS --connect-timeout 15 -o "$DIR/sample.itch.gz" "$u"; then ok=1; break; fi
done
[ -n "$ok" ] || { echo "download failed from all mirrors"; exit 1; }

ls -l "$DIR/sample.itch.gz"
gunzip -t "$DIR/sample.itch.gz"
gunzip -f "$DIR/sample.itch.gz"   # -> tests/data/sample.itch

# Pin the golden from the fresh sample (deterministic pipeline):
#   cmake --build build && (cd "$ROOT" && ./build/tick_golden --update --max-msgs 20000000)
# Regression check afterwards:   ./build/tick_golden
# Cross-check vs python:         ./build/itch_replay tests/data/sample.itch \
#                                  --max-msgs 2000000 --crosscheck > /tmp/cc.txt
#                                python3 tools/crosscheck.py tests/data/sample.itch \
#                                  2000000 > /tmp/py.txt && diff /tmp/cc.txt /tmp/py.txt
echo "FETCH-OK"
