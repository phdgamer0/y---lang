#!/bin/bash
# usage: LIST=file mk.sh TAG [EMIT=0]: emit with build/release/ymm (unless EMIT=0), compile to .o, normalised dump to .asm
R=/home/phd/Desktop/CppStuff/Projects/y--lang/y---lang/.claude/worktrees/int
S=/tmp/claude-1000/s/410965160970/scratchpad/emitter
T=$1; D=$S/$T; mkdir -p $D
one() {
  f=$1; n=$(echo $f | sed 's#/#_#g'); D=$2; R=$3
  cd $R
  if [ "$EMIT" != 0 ]; then timeout 60 ${BIN:-$R/build/release/ymm} --emit-cpp $f -o $D/$n.cpp >/dev/null 2>&1 || { echo EMITFAIL $f; return; }; fi
  c++ -std=c++17 -O3 -w -fPIE -ffp-contract=off -DYLANG_NO_HEAVY_INCLUDES -I${INC:-$R/include}/ylang -I${INC:-$R/include} -c $D/$n.cpp -o $D/$n.o 2>$D/$n.cerr || { echo COMPFAIL $f; return; }
  objdump -d --no-show-raw-insn -C $D/$n.o | python3 $S/norm.py > $D/$n.asm
}
export -f one
export S EMIT INC BIN
cat ${LIST:-$S/sample.txt} | xargs -P3 -I{} bash -c "one {} $D $R"
