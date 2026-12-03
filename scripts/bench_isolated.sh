#!/usr/bin/env bash
# Run benchmark programs on one CPU core that nothing else may use, at real-time priority, and print
# instructions, cycles and best wall time for each configuration. Needs root (cgroup limits, chrt, cpufreq).
#
# usage: sudo scripts/bench_isolated.sh <ymm binary> <base ymm binary or -> <program.ymm>...
#   configurations run for each program: base binary (if given), then the binary with no variables,
#   with YMM_NOCYCLE=1, and with YMM_NOCYCLE=1 YMM_NOGC=1
# output: a markdown table on stdout; redirect it to a file.
set -u
[ "$(id -u)" = 0 ] || { echo "run with sudo" >&2; exit 1; }
[ $# -ge 3 ] || { sed -n 2,8p "$0" >&2; exit 1; }
ymm=$(realpath "$1"); base=$2; shift 2
[ "$base" = - ] || base=$(realpath "$base")
core=$(( $(nproc) - 1 ))
others="0-$(( core - 1 ))"
runs=${RUNS:-5}

restore() {
	for s in user.slice system.slice init.scope; do systemctl set-property --runtime "$s" AllowedCPUs= 2>/dev/null; done
	[ -n "${gov:-}" ] && echo "$gov" > /sys/devices/system/cpu/cpu$core/cpufreq/scaling_governor 2>/dev/null
}
trap restore EXIT
# every other process leaves the core; a measured run goes into its own top-level slice (not limited) and is pinned to the core
for s in user.slice system.slice init.scope; do systemctl set-property --runtime "$s" AllowedCPUs="$others" || exit 1; done
gov=$(cat /sys/devices/system/cpu/cpu$core/cpufreq/scaling_governor 2>/dev/null)
echo performance > /sys/devices/system/cpu/cpu$core/cpufreq/scaling_governor 2>/dev/null

measure() { # label, binary, env assignments..., then program is $prog
	local label=$1 bin=$2; shift 2
	local best="" ins="" cyc="" out
	for _ in $(seq "$runs"); do
		out=$(cd "$(dirname "$prog")" && env "$@" systemd-run --quiet --scope --slice=ymmbench.slice \
			chrt -f 50 taskset -c "$core" perf stat -x, -e instructions:u,cycles:u,task-clock \
			timeout 600 "$bin" "$(basename "$prog")" 2>&1 >/dev/null </dev/null | grep -E 'instructions|cycles|task-clock')
		local i c t
		i=$(echo "$out" | awk -F, '/instructions/{print $1}'); c=$(echo "$out" | awk -F, '/cycles/{print $1}')
		t=$(echo "$out" | awk -F, '/task-clock/{print $1}')
		[ -z "$best" ] || awk "BEGIN{exit !($t < $best)}" && { best=$t; ins=$i; cyc=$c; }
	done
	printf '| %s | %s | %.1f | %.1f | %.1f |\n' "$(basename "$prog" .ymm)" "$label" \
		"$(awk "BEGIN{print $ins/1e6}")" "$(awk "BEGIN{print $cyc/1e6}")" "$best"
}

echo "core $core isolated, $runs runs each, best wall time kept"
echo "| program | configuration | instructions (M) | cycles (M) | task-clock (ms) |"
echo "|---|---|---:|---:|---:|"
for prog in "$@"; do
	prog=$(realpath "$prog")
	[ "$base" = - ] || measure base "$base" X=1
	measure "prototype, off" "$ymm" X=1
	measure "check on" "$ymm" YMM_NOCYCLE=1
	measure "check on, collector off" "$ymm" YMM_NOCYCLE=1 YMM_NOGC=1
done
