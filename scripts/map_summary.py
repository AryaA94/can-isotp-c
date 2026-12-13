#!/usr/bin/env python3
"""Attribute the linked image's `.text` (code + read-only data) to its sources.

usage: map_summary.py selftest.map

Reads the GNU ld map file and credits each input section to the archive or object it came from.
An entry is credited at most up to the start of the next entry at a higher address. The linker
merges identical string constants, and the map then lists those sections at overlapping
addresses with their pre-merge sizes, so they cannot be credited byte for byte. Whatever part of
`.text` is left over after crediting is reported as one "padding and merged-string remainder"
line (computed by subtraction). The script fails if more was credited than `.text` holds, or if
the remainder is over 64 bytes.
"""
import os
import re
import sys

HEAD = re.compile(r"^\.text\s+(0x[0-9a-f]+)\s+(0x[0-9a-f]+)")
ENTRY = re.compile(r"^\s(\.\S+)\s+(0x[0-9a-f]+)\s+(0x[0-9a-f]+)\s+(\S+)")
NAME_ONLY = re.compile(r"^\s(\.\S+)\s*$")
CONT = re.compile(r"^\s+(0x[0-9a-f]+)\s+(0x[0-9a-f]+)\s+(\S+)")


def source_group(path: str) -> str:
    m = re.match(r"(.*\.a)\(", path)
    if m:
        return os.path.basename(m.group(1))
    return "program (self-test, startup, semihosting)"


def main() -> int:
    lines = open(sys.argv[1], encoding="utf-8", errors="replace").read().splitlines()
    start = next(i for i, ln in enumerate(lines) if ln.startswith("Linker script and memory map"))
    head = next(i for i in range(start, len(lines)) if HEAD.match(lines[i]))
    declared = int(HEAD.match(lines[head]).group(2), 16)

    entries = []  # (addr, size, source) in map order
    i = head + 1
    while i < len(lines) and not re.match(r"^\.\S", lines[i]):
        ln = lines[i]
        if (m := ENTRY.match(ln)):
            entries.append((int(m.group(2), 16), int(m.group(3), 16), m.group(4)))
        elif NAME_ONLY.match(ln) and i + 1 < len(lines) and (m := CONT.match(lines[i + 1])):
            entries.append((int(m.group(1), 16), int(m.group(2), 16), m.group(3)))
            i += 1
        i += 1
    entries = [e for e in entries if e[1]]

    starts = sorted({e[0] for e in entries})
    totals: dict[str, int] = {}
    seen: set[int] = set()
    for addr, size, src in entries:
        if addr in seen:
            continue  # merged into an earlier entry at the same address
        seen.add(addr)
        later = [a for a in starts if a > addr]
        credit = min(size, later[0] - addr) if later else size
        key = source_group(src)
        totals[key] = totals.get(key, 0) + credit

    credited = sum(totals.values())
    remainder = declared - credited
    width = max(len(k) for k in [*totals, "padding and merged-string remainder"])
    for key, n in sorted(totals.items(), key=lambda kv: -kv[1]):
        print(f"  {key:<{width}}  {n:>6} bytes")
    print(f"  {'padding and merged-string remainder':<{width}}  {remainder:>6} bytes")
    print(f"  {'total (.text)':<{width}}  {declared:>6} bytes")
    if remainder < 0 or remainder > 64:
        print(f"ERROR: credited {credited} of {declared} bytes; remainder {remainder}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
