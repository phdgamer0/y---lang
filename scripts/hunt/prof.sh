#!/bin/bash
# Profile native binaries: top symbols (perf record) and counters (perf stat).
# usage: scripts/hunt/prof.sh binary ...      output: <binary>.prof.txt next to each binary, a summary on stdout
set -u
export TMPDIR="$PWD/build/tmp"; mkdir -p "$TMPDIR"
for b in "$@"; do
    out="${b%.bin}.prof.txt"
    {
        echo "== $(basename "$b")"
        perf stat -e instructions:u,cycles:u,branches:u,branch-misses:u,cache-misses:u "$b" 2>&1 >/dev/null </dev/null | grep -E "instructions|cycles|branches|branch-misses|cache-misses|elapsed" | sed 's/  */ /g'
        perf record -q -e cycles:u -o "$TMPDIR/perf.data.$$" "$b" >/dev/null 2>&1 </dev/null
        perf report -i "$TMPDIR/perf.data.$$" --stdio --sort dso,symbol 2>/dev/null | grep -v "^#" | grep -v "^$" | head -${TOP:-14} | cut -c1-150
        rm -f "$TMPDIR/perf.data.$$"
    } > "$out" 2>&1
    cat "$out"
done
