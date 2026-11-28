#!/usr/bin/env bash
# usage: scripts/transpile_bench.sh [ymm] [prog.ymm ...]
# Prints VM time, native time (-O3) and the ratio for every program of tests/transpile/bench
# (or the programs given). "same" = the native output equals the VM output.
R=$(cd "$(dirname "$0")/.." && pwd)
YMM=${1:-$R/build/release/ymm}
[ $# -gt 0 ] && shift
YMM=$(readlink -f "$YMM")
S=${BENCH_SCRATCH:-$R/build/transpile_bench}
mkdir -p "$S/pch"
F="-w -O3 -std=c++17 -fPIE -DYLANG_NO_HEAVY_INCLUDES -I$R/include/ylang -I$R/include -I$R/src"
H=$(cat "$R"/include/ylang/*.hpp | sha1sum | cut -c1-12)
if [ ! -f "$S/pch/$H.stamp" ]; then
  rm -f "$S"/pch/*.gch "$S"/pch/*.stamp
  echo '#include "ylang/transpiler_runtime.hpp"' > "$S/pch/pch.hpp"
  c++ $F -x c++-header "$S/pch/pch.hpp" -o "$S/pch/pch.hpp.gch" && touch "$S/pch/$H.stamp"
fi
progs=("$@")
[ ${#progs[@]} -eq 0 ] && progs=("$R"/tests/transpile/bench/*.ymm)
now() { date +%s.%N; }
printf "%-24s %9s %9s %8s  %s\n" program vm_s native_s ratio status
for p in "${progs[@]}"; do
  n=$(basename "$p" .ymm)
  t0=$(now); timeout 120 "$YMM" "$p" </dev/null >"$S/$n.vm" 2>&1; t1=$(now)
  vm=$(echo "$t1-$t0" | bc)
  "$YMM" --emit-cpp "$p" -o "$S/$n.cpp" >/dev/null 2>&1
  if ! c++ $F -I"$S/pch" -include pch.hpp "$S/$n.cpp" -o "$S/$n.bin" -no-pie -rdynamic \
       -Wl,-rpath,"$(dirname "$YMM")" "$(dirname "$YMM")/libylang_core.so" -lm -ldl -lrt 2>"$S/$n.err"; then
    printf "%-24s %9.2f %9s %8s  %s\n" "$n" "$vm" - - cpp_error
    continue
  fi
  t2=$(now); timeout 120 "$S/$n.bin" </dev/null >"$S/$n.out" 2>&1; t3=$(now)
  st=same
  grep -v '^Program finished successfully' "$S/$n.vm" | cmp -s - "$S/$n.out" || st=DIFF
  nt=$(echo "$t3-$t2" | bc)
  printf "%-24s %9.2f %9.2f %8.2f  %s\n" "$n" "$vm" "$nt" "$(echo "scale=4; $nt/$vm" | bc)" "$st"
done
