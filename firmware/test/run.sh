#!/usr/bin/env bash
# Host build + run of the dynamic-weighing regression suite. No hardware needed.
#   firmware/test/run.sh
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
OUT="$(mktemp -d)"; trap 'rm -rf "$OUT"' EXIT
g++ -std=c++17 -O2 -Wall -Wextra -Wno-unused-parameter \
    "$HERE/babyband_test.cpp" "$HERE/../src/babyband.cpp" -lm -o "$OUT/babyband_test"
"$OUT/babyband_test"
echo
g++ -std=c++17 -O2 -Wall -Wextra -Wno-unused-parameter \
    "$HERE/dynweigh_test.cpp" "$HERE/../src/dynweigh.cpp" -lm -o "$OUT/dynweigh_test"
"$OUT/dynweigh_test"
