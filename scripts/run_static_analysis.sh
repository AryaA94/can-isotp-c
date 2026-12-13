#!/usr/bin/env bash
# Static analysis for first-party C: cppcheck, then clang-tidy (config in .clang-tidy).
# Usage: scripts/run_static_analysis.sh [build-dir]   (build dir needs compile_commands.json)
set -euo pipefail
cd "$(dirname "$0")/.."
BUILD="${1:-build}"

echo "== cppcheck $(cppcheck --version)"
cppcheck --std=c11 --enable=warning,style,performance,portability --inline-suppr \
  --error-exitcode=1 --suppress=missingIncludeSystem --quiet \
  -I libcan/include -I tools/candecode -I sim libcan sim tools fuzz tests

echo "== $(clang-tidy --version | head -n 2 | tr '\n' ' ')"
clang-tidy -p "$BUILD" --quiet \
  libcan/src/can.c libcan/src/isotp.c libcan/src/uds.c \
  tools/candecode/dbc.c tools/candecode/logfile.c tools/candecode/main.c tools/cansignal/main.c \
  tools/isotp_trace/main.c tools/isotp_peer/main.c
echo "static analysis: clean"
