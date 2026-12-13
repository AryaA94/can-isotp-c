#!/usr/bin/env bash
# Print the size figures quoted in the README for the Cortex-M4 build.
# usage: scripts/cortexm_report.sh [build-dir]   (default: build-arm; build it first, see README)
set -euo pipefail
build="${1:-build-arm}"
here="$(cd "$(dirname "$0")" && pwd)"
mapfile -t objs < <(find "$build/CMakeFiles/can_arm.dir" -name '*.obj' | sort)
mapfile -t sus < <(find "$build/CMakeFiles/can_arm.dir" -name '*.su' | sort)

echo "== toolchain"
arm-none-eabi-gcc --version | head -1
qemu-system-arm --version | head -1
echo
echo "== libcan objects (-Os, Cortex-M4 Thumb-2): text = code + read-only data; data/bss = static RAM"
arm-none-eabi-size "${objs[@]}"
arm-none-eabi-size -t "$build/libcan_arm.a" | tail -1
echo
echo "== largest single stack frames in libcan (-fstack-usage; per function, NOT a worst-case call chain)"
cat "${sus[@]}" | sort -t$'\t' -k2 -n -r | head -3 |
  awk -F'\t' '{n=split($1,a,":"); printf "  %-28s %s bytes\n", a[n], $2}'
echo
echo "== linked self-test image (libcan + program + soft-float/libm/libc pulled in by the linker)"
arm-none-eabi-size "$build/selftest.elf"
echo "   (bss includes the stack the linker script reserves, about 8 KiB, plus the test's static buffers)"
echo
echo "== where the linked image's code and read-only data comes from"
python3 "$here/map_summary.py" "$build/selftest.map"
