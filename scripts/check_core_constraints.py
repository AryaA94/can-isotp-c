#!/usr/bin/env python3
"""Verify two design claims about the core library (every file in libcan/src/):

  1. No dynamic allocation: no compiled object references a malloc-family symbol.
  2. No recursion: the compiler's own call graph (gcc -fdump-ipa-cgraph), merged across all
     the files, has no cycle. Merging matters: uds.c calls into isotp.c.

Usage: check_core_constraints.py [file.c ...]     (default: every libcan/src/*.c; needs gcc, nm)
Exit status 0 if both hold.
"""
import re
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SOURCES = [Path(a).resolve() for a in sys.argv[1:]] or sorted((ROOT / "libcan" / "src").glob("*.c"))
FORBIDDEN = {"malloc", "calloc", "realloc", "free", "aligned_alloc", "posix_memalign", "alloca"}


def nm(obj, flag):
    out = subprocess.run(["nm", flag, str(obj)], capture_output=True, text=True, check=True).stdout
    return {line.split()[-1] for line in out.splitlines() if line.strip()}


def main():
    graph, defined_in, undefined, defined = {}, {}, set(), set()
    with tempfile.TemporaryDirectory() as td:
        for src in SOURCES:
            obj = Path(td) / (src.stem + ".o")
            subprocess.run(["gcc", "-std=c11", "-I", str(ROOT / "libcan" / "include"), "-c", str(src),
                            "-fdump-ipa-cgraph", "-o", str(obj)], check=True, cwd=td)
            undefined |= nm(obj, "-u")
            defined |= nm(obj, "--defined-only")
            dump = next(Path(td).glob(f"{src.stem}.c.*.cgraph")).read_text()
            cur = None
            for line in dump.splitlines():
                m = re.match(r"^(\w+)/\d+ \(", line)
                if m:
                    cur = m.group(1)
                    graph.setdefault(cur, set())
                elif cur and line.strip().startswith("Type:") and "definition" in line:
                    defined_in.setdefault(cur, set()).add(src.name)  # a body, not just a declaration
                elif cur and line.strip().startswith("Calls:"):
                    graph[cur] |= {c.split("/")[0] for c in line.split("Calls:")[1].split()}

    # symbols the library defines itself are not external dependencies
    external = sorted(undefined - defined)
    bad = sorted(FORBIDDEN & undefined)
    clash = sorted(n for n, files in defined_in.items() if len(files) > 1)
    print("files checked:", ", ".join(s.name for s in SOURCES))
    print(f"undefined (external) symbols: {', '.join(external) or 'none'}")

    state, cycle = {}, []

    def visit(n, path):  # the checker itself recurses; it is a host script, not core code
        state[n] = 1
        for c in graph.get(n, ()):
            if state.get(c) == 1:
                cycle.append(path + [n, c])
            elif c in graph and state.get(c) is None:
                visit(c, path + [n])
        state[n] = 2

    for n in list(graph):
        if state.get(n) is None:
            visit(n, [])
    print(f"functions in merged call graph: {len(graph)}; cycles: {len(cycle)}")
    ok = not bad and not cycle and not clash
    if bad:
        print("FORBIDDEN allocation symbols referenced:", bad)
    if clash:
        print("same function name defined in two files (merged graph would be ambiguous):", clash)
    if cycle:
        print("recursion found:", " -> ".join(cycle[0]))
    print("core constraints: OK (no dynamic allocation, no recursion)" if ok else "core constraints: FAILED")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
