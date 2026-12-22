#!/usr/bin/env bash
# Parallel-speedup and overhead benchmarks of the native multi-worker runtime (docs/concurrency-workers.md).
#   tests/native_rt/bench.sh [path/to/ymm] [NAME...]
# Builds tests/native_rt/bench/*.ymm with `ymm -t`, runs each with YMM_WORKERS=1 and with the hardware thread count (best of 3 wall times), prints the speedup.
# BASE_YMM=/path/to/old/ymm adds a column: the same program built by that (single worker) ymm.
# Output of every run must be the same for every worker count.
set -u
here="$(cd "$(dirname "$0")" && pwd)"
ymm="${1:-$here/../../build/release/ymm}"
shift || true
ymm="$(cd "$(dirname "$ymm")" && pwd)/$(basename "$ymm")"
# one folder per checkout: a shared one let two worktrees overwrite (and run) each other's binaries
work="${NRT_BENCH_OUT:-/tmp/nrt_bench_$(cd "$here" && pwd -P | cksum | cut -d' ' -f1)}"
mkdir -p "$work"
nw=$(nproc)
names="$*"
[ -z "$names" ] && names="$(ls "$here/bench" | sed 's/\.ymm$//')"
best() { # best wall seconds of 3 runs of: $@
	local b=999999 s e
	for i in 1 2 3; do
		s=$(date +%s.%N); "$@" >/dev/null 2>&1; e=$(date +%s.%N)
		b=$(echo "$e - $s" | bc -l | awk '{ if ($1 < '"$b"') print $1; else print '"$b"' }')
	done
	echo "$b"
}
printf '%-18s %10s %10s %10s %8s  %s\n' program "old rt" "1 worker" "$nw workers" speedup output
for n in $names; do
	cp "$here/bench/$n.ymm" "$work/"
	(cd "$work" && "$ymm" -t -o "b_$n" "$n.ymm" >/dev/null 2>&1) || { echo "$n: build failed"; continue; }
	t0=-; if [ -n "${BASE_YMM:-}" ]; then (cd "$work" && "$BASE_YMM" -t -o "b0_$n" "$n.ymm" >/dev/null 2>&1) && t0=$(best "$work/b0_$n"); fi
	o1=$(YMM_WORKERS=1 "$work/b_$n" 2>&1 | md5sum)
	oN=$(YMM_WORKERS=$nw "$work/b_$n" 2>&1 | md5sum)
	t1=$(YMM_WORKERS=1 best "$work/b_$n")
	tN=$(YMM_WORKERS=$nw best "$work/b_$n")
	sp=$(echo "$t1 / $tN" | bc -l)
	same=same; [ "$o1" = "$oN" ] || same=DIFFERENT
	printf '%-18s %10s %9.3fs %9.3fs %7.2fx  %s\n' "$n" "$t0" "$t1" "$tN" "$sp" "$same"
done
