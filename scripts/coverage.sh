#!/usr/bin/env bash
# Build with gcov instrumentation, run the whole CTest suite, and report line and branch coverage
# of the core library (libcan/src/*.c). Needs gcc and `pip install -r requirements-coverage.txt`
# (plus requirements.txt for the Python cross-check tests).
#
# usage: scripts/coverage.sh [build-dir]        (default: build-cov)
# Writes an HTML report to <build-dir>/coverage/index.html.
set -euo pipefail
cd "$(dirname "$0")/.."
build="${1:-build-cov}"

cmake -S . -B "$build" -G Ninja -DCMAKE_C_COMPILER=gcc -DCAN_COVERAGE=ON >/dev/null
cmake --build "$build" >/dev/null
find "$build" -name '*.gcda' -delete        # start from zero so numbers do not accumulate across runs
ctest --test-dir "$build" 2>&1 | tail -4

mkdir -p "$build/coverage"
common=(--root . --object-directory "$build" --filter 'libcan/src/' --exclude-throw-branches --exclude-unreachable-branches)
echo
echo "== line coverage, libcan/src (tests + tools + cross-checks all run; only libcan is measured)"
gcovr "${common[@]}" --txt --txt-metric line
echo
echo "== branch coverage"
gcovr "${common[@]}" --txt --txt-metric branch
echo
gcovr "${common[@]}" --html-details "$build/coverage/index.html" >/dev/null
echo "HTML report: $build/coverage/index.html"

# Regression floor, set a little below the measured numbers so a real drop fails CI. It is not a target.
gcovr "${common[@]}" --fail-under-line 95 --fail-under-branch 95 >/dev/null
echo "floor ok: line and branch coverage are both at least 95%"
