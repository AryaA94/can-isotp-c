#!/usr/bin/env bash
# Print every measured number quoted in the README, from fresh runs.
# Usage: scripts/results.sh [build-dir]
set -euo pipefail
cd "$(dirname "$0")/.."
BUILD="${1:-build}"
cmake -S . -B "$BUILD" >/dev/null
cmake --build "$BUILD" >/dev/null

echo "== unit tests (Unity): functions run per suite"
total=0
for t in "$BUILD"/tests/test_*; do
  [ -x "$t" ] || continue
  line=$("$t" | grep -E '^[0-9]+ Tests ')
  n=${line%% *}
  printf '   %-14s %s\n' "$(basename "$t")" "$line"
  total=$((total + n))
done
echo "   total unit-test functions: $total"

echo "== CTest entries"
ctest --test-dir "$BUILD" -N | tail -n 1

echo "== libcan vs cantools: generated vectors (seed 1)"
mkdir -p "$BUILD/vectors"
python3 scripts/gen_vectors.py --seed 1 --out "$BUILD/vectors/signals.txt" 2>&1 | sed 's/^/   /'
"$BUILD"/tests/crosscheck_vectors "$BUILD/vectors/signals.txt" | sed 's/^/   /'

echo "== candecode vs cantools + python-can"
python3 scripts/golden_candecode.py --candecode "$BUILD/tools/candecode/candecode" \
  --dbc examples/sample.dbc --log examples/sample.log --golden examples/sample.golden.csv | sed 's/^/   /'
python3 scripts/golden_candecode.py --candecode "$BUILD/tools/candecode/candecode" \
  --random 200 --seed 1 | sed 's/^/   /'

echo "== libcan ISO-TP vs python-can-isotp (independent implementation), both directions"
python3 scripts/crosscheck_isotp.py --peer "$BUILD/tools/isotp_peer/isotp_peer" | sed 's/^/   /'

echo "== simulated UDS 0x22 exchange: isotp_trace default request (22 F1 90)"
"$BUILD"/tools/isotp_trace/isotp_trace | tail -n 1 | sed 's/^/   /'

echo "== core constraints"
python3 scripts/check_core_constraints.py | sed 's/^/   /'

echo "== size (lines, via wc -l)"
wc -l libcan/src/*.c libcan/include/libcan/*.h tools/candecode/*.c tools/candecode/*.h \
  tools/cansignal/main.c tools/isotp_trace/main.c tools/isotp_peer/main.c sim/loopback.h \
  | sed 's/^/   /'
