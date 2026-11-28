#!/usr/bin/env bash
# usage: scripts/transpile_opt_check.sh [ymm] [prog.ymm ...]
# Compiles every program (default tests/transpile/*.ymm) with `ymm --emit-cpp` at -O0 and at -O3, runs both and
# reports every program whose output or exit status differs: that is undefined behaviour in the generated code.
# JOBS=8 sets the parallelism, SCRATCH the work directory (default build/opt_check).
R=$(cd "$(dirname "$0")/.." && pwd)
YMM=$(readlink -f "${1:-$R/build/release/ymm}")
[ $# -gt 0 ] && shift
S=${SCRATCH:-$R/build/opt_check}
JOBS=${JOBS:-8}
mkdir -p "$S/pch0" "$S/pch3" "$S/tmp"
export TMPDIR="$S/tmp"
H=$(cat "$R"/include/ylang/*.hpp | sha1sum | cut -c1-12)
FLAGS="-w -std=c++17 -fPIE -DYLANG_NO_HEAVY_INCLUDES -I$R/include/ylang -I$R/include -I$R/src"
for L in 0 3; do
  if [ ! -f "$S/pch$L/$H.stamp" ]; then
    rm -f "$S"/pch$L/*.gch "$S"/pch$L/*.stamp
    echo '#include "ylang/transpiler_runtime.hpp"' > "$S/pch$L/pch.hpp"
    c++ $FLAGS -O$L -x c++-header "$S/pch$L/pch.hpp" -o "$S/pch$L/pch.hpp.gch" && touch "$S/pch$L/$H.stamp"
  fi
done
one() {
  p=$1; n=$(basename "$p" .ymm); d=$(dirname "$p")
  "$YMM" --emit-cpp "$p" -o "$S/$n.cpp" >/dev/null 2>&1 || { echo "SKIP $n (no C++)"; return; }
  for L in 0 3; do
    c++ $FLAGS -O$L -I"$S/pch$L" -include pch.hpp "$S/$n.cpp" -o "$S/$n.O$L" -no-pie -rdynamic \
      -Wl,-rpath,"$(dirname "$YMM")" "$(dirname "$YMM")/libylang_core.so" -lm -ldl -lrt 2>"$S/$n.err$L" || { echo "CPPERR $n -O$L"; return; }
    w=$(mktemp -d -p "$S/tmp"); cp -r "$d"/. "$w"/
    (cd "$w" && timeout 20 "$S/$n.O$L" </dev/null >"$S/$n.out$L" 2>&1; echo "rc=$?" >>"$S/$n.out$L")
    rm -rf "$w"
  done
  if cmp -s "$S/$n.out0" "$S/$n.out3"; then echo "same $n"; else echo "DIFF $n"; fi
}
export -f one; export S YMM FLAGS
progs=("$@")
[ ${#progs[@]} -eq 0 ] && progs=("$R"/tests/transpile/*.ymm)
printf '%s\n' "${progs[@]}" | xargs -d '\n' -P "$JOBS" -I{} bash -c 'one "$0"' {} | sort | tee "$S/summary.txt" | grep -v '^same'
echo "$(grep -c '^same' "$S/summary.txt") same, $(grep -vc '^same' "$S/summary.txt") not"
