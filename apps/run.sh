#!/usr/bin/env bash
# Runs every application on the VM and as a native build and compares stdout, stderr and exit status byte for byte.
# usage: apps/run.sh [app ...]      YMM=path/to/ymm, OUT=folder for the binaries, WORKERS="1 4" for programs that use tasks, KEEP=1 skips the native build when the binary exists
# apps/<name>/cases: one case per line, `arguments [< input file]`, run inside the application's folder; `#` starts a comment.
# The folder work/ holds a copy of fixtures/ (if there is one) before each run and is removed after it.
# An empty argument list is written as `-`. Every application is a yenv project: the entry point is src/main.ymm.
set -u
here="$(cd "$(dirname "$0")" && pwd)"
ymm="${YMM:-$here/../build/release/ymm}"
out="${OUT:-/tmp/b_apps_out}"
mkdir -p "$out"
export YENV_HOME="${YENV_HOME:-$here/../build/yenv-home}" # the libraries
ulimit -c 0
fail=0
# (the old backend names a module's file with its whole path)
# an uncaught error: the VM also quotes the source line and lists the calls; both must agree on the rest. The VM's lint warnings (`warning...` up to an empty line) are not the program's
tidy() { awk -v here="$here/$app" '/^warning: .*\([0-9]+ warnings?\)$/ {next} /^[0-9]+ (requests|orders)\/s$/ {next} /^[a-z]+: [0-9.]+ s$/ {next} /^warning[:[]/ {skip = 1} !skip && !/^ *([0-9]+ )?\|/ && !/^ +[^ ].* at [^ ]+\.ymm:[0-9]+:[0-9]+/ && !/^ *= called from:/ {sub(/  in [^ ]+\(\)$/, ""); sub(/^ +-->/, "-->"); sub(/^ +=/, "="); sub(here "/", ""); print} /^$/ {skip = 0}' "$1"; }
fresh() { rm -rf work; mkdir work; [ ! -d fixtures ] || cp -r fixtures/. work/; }
[ $# -gt 0 ] || set -- $(cd "$here" && for d in */cases; do echo "${d%/cases}"; done)
for app in "$@"; do
	cd "$here/$app" || exit 1
	bin="$out/$app"
	if [ -z "${KEEP:-}" ] || [ ! -x "$bin" ]; then
		t0=$(date +%s.%N)
		if ! timeout 900 "$ymm" -t "src/main.ymm" -o "$bin" > "$out/$app.build" 2>&1; then
			echo "BUILD FAIL $app (see $out/$app.build)"; grep -m3 -A3 '^error' "$out/$app.build"; fail=$((fail + 1)); rm -f "$bin"
		fi
		[ -x "$bin" ] && strict="$("$ymm" --emit-cpp --strict-report "src/main.ymm" -o /dev/null 2>&1 | grep '^strict-native' | sed 's/strict-native: //')"
		[ -x "$bin" ] && [ "$strict" != yes ] && echo "  $app: NOT on the strict backend ($strict)"
		[ -x "$bin" ] && printf '%s: built in %.1f s\n' "$app" "$(echo "$(date +%s.%N) - $t0" | bc)"
	fi
	n=0
	while IFS= read -r line || [ -n "$line" ]; do
		case "$line" in ''|'#'*) continue ;; esac
		n=$((n + 1))
		case "$line" in -|'- '*) line="${line#-}" ;; esac
		case "$line" in *'<'*) ;; *) line="$line < /dev/null" ;; esac
		fresh
		eval "/usr/bin/time -f '%e s %M KB' -o '$out/vm.time' timeout ${LIMIT:-300} '$ymm' --quiet src/main.ymm $line" > "$out/vm.out" 2> "$out/vm.err"; vrc=$?
		[ -x "$bin" ] || { echo "  vm   $app #$n (rc=$vrc)  $(tail -1 "$out/vm.time")"; continue; }
		for w in ${WORKERS:-1}; do
			fresh
			eval "YMM_WORKERS=$w /usr/bin/time -f '%e s %M KB' -o '$out/nat.time' timeout ${LIMIT:-300} '$bin' $line" > "$out/nat.out" 2> "$out/nat.err"; nrc=$?
			if cmp -s "$out/vm.out" "$out/nat.out" && cmp -s <(tidy "$out/vm.err") <(tidy "$out/nat.err") && [ $vrc = $nrc ]; then
				echo "  ok   $app #$n (rc=$vrc, w=$w)  vm $(tail -1 "$out/vm.time")  native $(tail -1 "$out/nat.time")"
			else
				echo "  DIFF $app #$n: $line (vm rc=$vrc native rc=$nrc, w=$w)"; fail=$((fail + 1))
				diff "$out/vm.out" "$out/nat.out" | head -${LINES_SHOWN:-6}; diff <(tidy "$out/vm.err") <(tidy "$out/nat.err") | head -${LINES_SHOWN:-6}
			fi
		done
	done < cases
	rm -rf work
done
[ $fail = 0 ] && echo "all equal" || echo "$fail problem(s)"
exit $((fail > 0))
