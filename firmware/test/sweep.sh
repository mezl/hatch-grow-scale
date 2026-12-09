#!/usr/bin/env bash
# How much does waiting longer on the pad help? Sweeps the estimate error
# against time on the scale, for the shipped window caps and for a raised one.
#   firmware/test/sweep.sh [duration_s]
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
OUT="$(mktemp -d)"; trap 'rm -rf "$OUT"' EXIT
DUR="${1:-60}"
build() { g++ -std=c++17 -O2 "$@" "$HERE/dynweigh_sweep.cpp" "$HERE/../src/dynweigh.cpp" -lm -o "$OUT/s"; "$OUT/s" "$DUR"; }
echo "=== shipped configuration ==="
build
echo "=== with the wild-motion cap raised to 60 s ==="
build -DDW_WIN_WILD_MS=60000 -DDW_WIN_BUSY_MS=60000 -DDW_CAP=4096
