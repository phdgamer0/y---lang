#!/bin/bash
# Compile generated C++ files at -O3 (precompiled header) and measure them: best wall time of 5 runs and user instructions.
# usage: scripts/hunt/bench1.sh file.cpp|binary|prog.ymm ...     (run from the repository root)
#   file.cpp  -> compiled to file.bin next to it (skipped when the binary is newer), then measured
#   prog.ymm  -> measured in the VM
#   other     -> an executable, measured as it is (hand-written C++)
# Environment: HUNT (scratch), OPT (default -O3), HDR (include dir of the runtime header to use, default include/ylang),
#   EXTRA (more compiler / linker arguments), RUNS (default 5).
set -u
R="$PWD"; HUNT="${HUNT:-/run/media/phd/New Volume1/ymm-work/hunt-tp}"; OPT="${OPT:--O3}"; RUNS="${RUNS:-5}"
HDR="${HDR:-$R/include/ylang}"
export TMPDIR="$R/build/tmp"; mkdir -p "$TMPDIR"
F="-w -std=c++17 -fPIE -DYLANG_NO_HEAVY_INCLUDES -I$HDR -I$R/include -I$R/src"
tag="$(echo "$OPT$HDR${EXTRA_PCH:-}" | md5sum | cut -c1-10)"
P="$HUNT/pch/$tag"
measure() { # command... -> "wall_s instr_M"
    local best=999999 ins=0 i t n
    for i in $(seq "$RUNS"); do
        t="$( { perf stat -x, -e instructions:u -o "$TMPDIR/perf.$$" "$@" >/dev/null 2>&1 </dev/null; } 2>&1; s=$(date +%s%N); "$@" >/dev/null 2>&1 </dev/null; e=$(date +%s%N); echo $(( (e - s) / 1000 )) )"
        n="$(grep instructions "$TMPDIR/perf.$$" | cut -d, -f1)"
        [ "$t" -lt "$best" ] && best="$t"
        [ "$ins" = 0 ] || [ "${n:-0}" -lt "$ins" ] && ins="${n:-0}"
    done
    rm -f "$TMPDIR/perf.$$"
    awk -v t="$best" -v n="$ins" 'BEGIN { printf "%8.3f s %9.1f Minstr", t / 1e6, n / 1e6 }'
}
for f in "$@"; do
    case "$f" in
    *.cpp)
        bin="${f%.cpp}.bin"
        if [ ! -f "$bin" ] || [ "$f" -nt "$bin" ]; then
            if [ ! -f "$P/pch.hpp.gch" ]; then
                mkdir -p "$P"; echo '#include "transpiler_runtime.hpp"' > "$P/pch.hpp"
                c++ $F $OPT ${EXTRA_PCH:-} -x c++-header "$P/pch.hpp" -o "$P/pch.hpp.gch" || exit 2
            fi
            c++ $F $OPT ${EXTRA_PCH:-} -I"$P" -include pch.hpp "$f" -o "$bin" -no-pie -rdynamic -Wl,-rpath,"$R/build/release" "$R/build/release/libylang_core.so" -lm -ldl -lrt ${EXTRA:-} 2> "${f%.cpp}.cxxerr" || { echo "$(basename "$f"): C++ error: $(grep -m1 error "${f%.cpp}.cxxerr")"; continue; }
        fi
        printf '%-34s %s\n' "$(basename "$f")" "$(measure "$bin")" ;;
    *.ymm) printf '%-34s %s\n' "$(basename "$f") (VM)" "$(measure "$R/build/release/ymm" "$f")" ;;
    *) printf '%-34s %s\n' "$(basename "$f")" "$(measure "$f")" ;;
    esac
done
