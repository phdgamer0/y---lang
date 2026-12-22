#!/usr/bin/env bash
# N8 (D204): the four n8_* benchmarks, native with the bridge code (YMM_NO_METHODS=1, what the emitter wrote before N8) against native with plain C++ methods.
# usage: tests/bench_native/n8_run.sh [path/to/ymm]   (builds into a temp dir; the four-task program runs on 1, 2 and 4 workers)
set -eu
here="$(cd "$(dirname "$0")" && pwd)"
ymm="${1:-$here/../../build/release/ymm}"
w="$(mktemp -d)"; trap 'rm -rf "$w"' EXIT
for b in n8_str_rounds n8_str_methods n8_list_methods n8_str_tasks; do
	YMM_NO_METHODS=1 "$ymm" -t "$here/$b.ymm" -o "$w/${b}_old" >/dev/null 2>&1
	"$ymm" -t "$here/$b.ymm" -o "$w/${b}_new" >/dev/null 2>&1
	for v in old new; do
		for n in $([ $b = n8_str_tasks ] && echo "1 2 4" || echo 1); do
			s=$(date +%s.%N); YMM_WORKERS=$n "$w/${b}_$v" > "$w/$b.$v.out"; e=$(date +%s.%N)
			printf '%-16s %-3s workers=%s %6.2fs\n' "$b" "$v" "$n" "$(echo "$e - $s" | bc)"
		done
	done
	cmp "$w/$b.old.out" "$w/$b.new.out" || echo "OUTPUT DIFFERS: $b"
done
