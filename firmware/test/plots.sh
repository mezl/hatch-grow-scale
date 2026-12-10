#!/usr/bin/env bash
# Regenerate the figures in docs/DYNAMIC_WEIGHING.md from the shipped estimator.
#   firmware/test/plots.sh
# Needs g++ and Python with matplotlib (pip install matplotlib). The SVGs are
# deterministic: on unchanged code (and the same matplotlib) this rewrites every
# file byte for byte, so a figure that shows up in `git status` afterwards means the estimator changed.
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$HERE/../.."
OUT="$(mktemp -d)"; trap 'rm -rf "$OUT"' EXIT
PY="${PYTHON:-python3}"
"$PY" -c 'import matplotlib' 2>/dev/null || { echo "needs matplotlib: pip install matplotlib (or PYTHON=/path/to/python)"; exit 1; }
g++ -std=c++17 -O2 -Wall -Wextra -Wno-unused-parameter \
    "$HERE/dynweigh_plotdata.cpp" "$ROOT/firmware/src/dynweigh.cpp" "$ROOT/firmware/src/babyband.cpp" \
    -lm -o "$OUT/plotdata"
mkdir -p "$OUT/csv"
"$OUT/plotdata" "$OUT/csv"
"$PY" "$ROOT/tools/plot_dynweigh.py" "$OUT/csv" "$ROOT/docs/img/dynweigh"
