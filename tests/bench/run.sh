#!/usr/bin/env bash
# usage: tests/bench/run.sh [ymm]   best of 3 wall seconds per benchmark
here="$(cd "$(dirname "$0")" && pwd)"
ymm="${1:-$here/../../build/release/ymm}"
for f in "$here"/*.ymm; do
  best=999
  for k in 1 2 3; do
    /usr/bin/time -o /tmp/ymm_bench_t -f %U timeout 60 "$ymm" "$f" </dev/null >/dev/null 2>&1
    t=$(tail -1 /tmp/ymm_bench_t)
    best=$(echo "$t $best" | awk '{print ($1<$2)?$1:$2}')
  done
  echo "$(basename "$f" .ymm) $best"
done
