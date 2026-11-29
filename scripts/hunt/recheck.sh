#!/bin/bash
# Do the repro programs still differ with another build of ymm? One line per program.
# usage: scripts/hunt/recheck.sh <root of a built ymm tree> [prog.ymm ...]   (default: tests/hunt/transpiler/*.ymm of this tree)
T="$(realpath "$1")"; shift
HERE="$PWD"; W="${HUNT:-/run/media/phd/New Volume1/ymm-work/hunt-tp}/recheck"; mkdir -p "$W/pch" "$T/build/tmp"
export TMPDIR="$T/build/tmp"
F="-w -O0 -std=c++17 -fPIE -DYLANG_NO_HEAVY_INCLUDES -I$T/include/ylang -I$T/include -I$T/src"
echo '#include "ylang/transpiler_runtime.hpp"' > "$W/pch/pch.hpp"
c++ $F -x c++-header "$W/pch/pch.hpp" -o "$W/pch/pch.hpp.gch" || exit 2
[ $# -eq 0 ] && set -- "$HERE"/tests/hunt/transpiler/*.ymm
for p in "$@"; do
    n="$(basename "$p" .ymm)"; cp "$p" "$W/$n.ymm"; cd "$W" || exit 1
    vm="$(timeout 20 "$T/build/release/ymm" "$n.ymm" 2>"$n.vmerr" | grep -v '^Program finished'; echo "rc=${PIPESTATUS[0]}")"
    if ! timeout 60 "$T/build/release/ymm" --emit-cpp "$n.ymm" -o "$n.cpp" 2>/dev/null; then
        grep -q "SyntaxError" "$n.vmerr" && echo "$n: still a compile error in the front end" || echo "$n: emit failed"
        continue
    fi
    if ! c++ $F -I"$W/pch" -include pch.hpp "$n.cpp" -o "$n.bin" -no-pie -rdynamic -Wl,-rpath,"$T/build/release" "$T/build/release/libylang_core.so" -lm -ldl -lrt 2>"$n.cxxerr"; then
        echo "$n: STILL: C++ compile error"; continue
    fi
    nat="$(timeout 20 "./$n.bin" 2>/dev/null; echo "rc=$?")"
    [ "$vm" = "$nat" ] && echo "$n: fixed (same output)" || echo "$n: STILL differs"
done
