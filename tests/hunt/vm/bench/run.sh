#!/usr/bin/env bash
# usage: tests/hunt/vm/bench/run.sh ymm [N] [file...]
# best of N (default 5) wall seconds and user-mode instructions (millions) per workload:
# the w_*.ymm here plus tests/bench and tests/transpile/bench. Instruction counts do not depend on machine load.
here="$(cd "$(dirname "$0")" && pwd)"
ymm="$1"; n="${2:-5}"; shift; shift
files=("$@")
[ ${#files[@]} = 0 ] && files=("$here"/w_*.ymm "$here"/../../../bench/*.ymm "$here"/../../../transpile/bench/*.ymm)
tmp="$(mktemp)"
for f in "${files[@]}"; do
	best=999 ins=0
	for k in $(seq "$n"); do
		perf stat -x, -e instructions:u -o "$tmp" -- "$ymm" "$f" </dev/null >/dev/null 2>&1
		i=$(awk -F, '/instructions/ {print $1}' "$tmp")
		/usr/bin/time -o "$tmp.t" -f %e "$ymm" "$f" </dev/null >/dev/null 2>&1
		t=$(tail -1 "$tmp.t")
		best=$(echo "$t $best" | awk '{print ($1<$2)?$1:$2}')
		ins=$i
	done
	printf '%-22s %6.2f s %9.0f Mi\n' "$(basename "$f" .ymm)" "$best" "$(echo "$ins" | awk '{print $1/1e6}')"
done
rm -f "$tmp" "$tmp.t"
