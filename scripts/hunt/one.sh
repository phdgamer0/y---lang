#!/bin/bash
# VM output and native output of one program, side by side (diff). Run from the repository root.
# usage: scripts/hunt/one.sh prog.ymm [extra compiler flags, default -O0]
# Keeps <scratch>/one/<stem>.cpp and the binary. Scratch: $HUNT.
set -u
HUNT="${HUNT:-/run/media/phd/New Volume1/ymm-work/hunt-tp}"
R="$PWD"; S="$HUNT/one"; mkdir -p "$S/pch" "$R/build/tmp"
export TMPDIR="$R/build/tmp"
src="$(realpath "$1")"; shift
opt="${*:--O0}"
stem="$(basename "$src" .ymm)"
F="-w -std=c++17 -fPIE -DYLANG_NO_HEAVY_INCLUDES -I$R/include/ylang -I$R/include -I$R/src"
tag="$(echo "$opt" | tr -c 'A-Za-z0-9\n' '_')"
if [ ! -f "$S/pch/$tag/pch.hpp.gch" ]; then
    mkdir -p "$S/pch/$tag"; echo '#include "ylang/transpiler_runtime.hpp"' > "$S/pch/$tag/pch.hpp"
    c++ $F $opt -x c++-header "$S/pch/$tag/pch.hpp" -o "$S/pch/$tag/pch.hpp.gch" || exit 2
fi
cd "$(dirname "$src")"
"$R/build/release/ymm" "$(basename "$src")" 2> "$S/$stem.vmerr" | grep -v "^Program finished" > "$S/$stem.vm"; echo "rc=${PIPESTATUS[0]}" >> "$S/$stem.vm"
"$R/build/release/ymm" --emit-cpp "$(basename "$src")" -o "$S/$stem.cpp" 2> "$S/$stem.emiterr" || { echo "emit failed"; head -5 "$S/$stem.emiterr"; exit 1; }
c++ $F $opt -I"$S/pch/$tag" -include pch.hpp "$S/$stem.cpp" -o "$S/$stem.bin" -no-pie -rdynamic -Wl,-rpath,"$R/build/release" "$R/build/release/libylang_core.so" -lm -ldl -lrt 2> "$S/$stem.cxxerr" || { echo "C++ compile failed"; grep -m5 "error" "$S/$stem.cxxerr"; exit 1; }
"$S/$stem.bin" > "$S/$stem.nat" 2> "$S/$stem.naterr"; echo "rc=$?" >> "$S/$stem.nat"
if diff "$S/$stem.vm" "$S/$stem.nat" > "$S/$stem.diff"; then echo "SAME ($(wc -l < "$S/$stem.vm") lines)"; else echo "DIFF (< vm, > native)"; head -${LINES_MAX:-30} "$S/$stem.diff"; fi
grep -m1 -h "^error\|rror" "$S/$stem.vmerr" | sed 's/\x1b\[[0-9;]*m//g' | sed 's/^/vm stderr: /'
grep -m1 -h "^error\|rror" "$S/$stem.naterr" | sed 's/\x1b\[[0-9;]*m//g' | sed 's/^/native stderr: /'
