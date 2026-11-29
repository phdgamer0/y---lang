#!/bin/bash
# usage (repo root, source-tree build): bash tests/transpile/todo/driver_concurrent_t.sh
# Expected: "prog 1", "prog 2", "prog 3". Seen: "prog 3" three times (src/yrun.cpp: shared transpiled.cpp / transpiled_bin).
Y=$PWD/build/release/ymm
D=$(mktemp -d)
for k in 1 2 3; do echo "define function main(): { println(\"prog $k\") }" > "$D/cc$k.ymm"; done
for k in 1 2 3; do ("$Y" -t "$D/cc$k.ymm" >"$D/cc$k.log" 2>&1) & done
wait
for k in 1 2 3; do "$D/cc$k"; done
rm -rf "$D"
