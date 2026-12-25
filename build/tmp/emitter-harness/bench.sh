#!/bin/bash
# bench.sh TAG LIBDIR : link the bench cpp of TAG against LIBDIR, perf stat instructions:u
R=/home/phd/Desktop/CppStuff/Projects/y--lang/y---lang/.claude/worktrees/int
S=/tmp/claude-1000/s/410965160970/scratchpad/emitter
T=$1; L=$2; D=$S/$T
one() {
  f=$1; D=$2; L=$3; R=$4; n=$(basename $f .cpp)
  c++ -std=c++17 -O3 -w -fPIE -ffp-contract=off -DYLANG_NO_HEAVY_INCLUDES -I$R/include/ylang -I$R/include $f -o $D/$n.bin -pthread -no-pie -rdynamic -Wl,-rpath,$L $L/libylang_core.so -lm -ldl -lrt 2>$D/$n.lerr || { echo LINKFAIL $n; return; }
  ins=$(perf stat -x, -e instructions:u $D/$n.bin 2>&1 >$D/$n.out </dev/null | grep instructions | cut -d, -f1)
  echo "$n $ins" >> $D/bench.txt
  rm -f $D/$n.bin
}
export -f one
rm -f $D/bench.txt
ls $D/tests_transpile_bench_*.cpp | xargs -P3 -I{} bash -c "one {} $D $L $R"
sort -o $D/bench.txt $D/bench.txt
