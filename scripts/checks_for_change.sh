#!/usr/bin/env bash
# Run only the checks a change can affect, chosen from the files changed since BASE.
# usage: scripts/checks_for_change.sh [BASE (default: origin/feature-transpiler)] [--dry-run]
#   --dry-run prints the chosen checks without running them.
# Rule: the corpus (3.8k example programs and book examples, scripts/transpile_check.py) runs only when the VM, the
# compiler, the shared runtime or the old transpiler changed: a strict-only change cannot change what those
# non-strict programs print. Strict changes run the strict suites; a checker change also runs the strict examples check.
set -u
here="$(cd "$(dirname "$0")/.." && pwd)"
cd "$here" || exit 1
base=origin/feature-transpiler dry=0
for a in "$@"; do [ "$a" = --dry-run ] && dry=1 || base=$a; done
ymm=build/release/ymm
jobs="${YMM_JOBS:-$(nproc)}"  # all cores by default; YMM_JOBS=4 on a shared machine
# the book examples sit next to the main checkout; from a worktree `..` is .claude/worktrees, so go through the common git dir
book="$(cd "$(git rev-parse --git-common-dir)/../.." && pwd)/ylang-book-work"
# program sandboxes stay on /tmp (RAM): on the HDD, 12 jobs of small-file churn stalled the machine on the ext4 journal
# (2026-12-17). Output is capped per program (scripts/transpile_check.py OUTPUT_CAP), so the RAM disk cannot fill.
changed=$( { git diff --name-only "$base"...HEAD; git diff --name-only HEAD; git ls-files --others --exclude-standard; } | sort -u)
[ -n "$changed" ] || { echo "nothing changed since $base"; exit 0; }

vm=0 old=0 checker=0 native=0 strict_tests=0 conc=0 ntask=0
while IFS= read -r f; do
	case "$f" in
	src/strict_task_rt.cpp | include/ylang/strict_task.hpp | src/task_rt.cpp | include/ylang/task_rt.hpp | src/ctx_switch_*) native=1 ntask=1 ;; # the native task runtime: the native lane and the runtime's own tests
	src/slab.cpp | include/ylang/slab.hpp | include/ylang/strict_new.hpp) native=1 ntask=1 ;; # the allocator of native programs
	tests/native_rt/*) ntask=1 ;;
	src/strict_rt.cpp | include/ylang/strict_rt.hpp | include/ylang/strict_rt_*.hpp | include/ylang/strict_native_rt.hpp | src/transpiler/strict_emit*.cpp | src/transpiler/strict_emit_internal.hpp | include/ylang/strict_emit.hpp) native=1 ;;
	src/strict_* | include/ylang/strict_*) checker=1 ;;
	tests/strict/*) strict_tests=1 ;;
	tests/transpile/bench/*) ;; # benchmark programs: scripts/strict_bench.py measures them, no check reads them
	include/ylang/transpiler_runtime.hpp | src/transpiler/* | include/ylang/transpiler.hpp | tests/transpile/*) old=1 ;;
	src/* | include/* | CMakeLists.txt) vm=1 ;; # the VM, compiler, parser, objects, stdlib: everything runs on them
	tests/concurrency/native*) ntask=1 ;; # the native lane
	tests/concurrency/*) conc=1 ;; # pending spec programs and their runner
	tests/*.ymm | tests/*.expected | tests/run.sh) vm=1 ;;
	docs/* | book/* | report.md | *.md | strict_examples/* | scripts/*) ;; # no program output can change
	*) vm=1 ;; # unknown: be safe
	esac
done <<< "$changed"

checks=()
# every language rule in every place, on the VM and natively (about a minute): first, because it names the rule that broke
{ [ $vm = 1 ] || [ $old = 1 ] || [ $native = 1 ]; } && checks+=("python3 scripts/rule_table.py --ymm $ymm -j $((jobs > 2 ? jobs / 2 : 1))")
[ $vm = 0 ] && [ $old = 0 ] && [ $native = 0 ] && [ $checker = 1 ] && checks+=("python3 scripts/rule_table.py --ymm $ymm -j $((jobs > 2 ? jobs / 2 : 1)) --vm-only")
[ $vm = 1 ] && checks+=("bash tests/run.sh $ymm")
[ $vm = 1 ] || [ $conc = 1 ] && checks+=("bash tests/concurrency/run.sh $ymm")
[ $vm = 1 ] || [ $ntask = 1 ] || [ $native = 1 ] && checks+=("bash tests/concurrency/native.sh $ymm")
[ $ntask = 1 ] && checks+=("bash tests/native_rt/run.sh")
# tests/run.sh runs tests/transpile and tests/strict itself, tests/strict/run.sh runs tests/strict/native: never both at once (they would share build paths)
[ $vm = 0 ] && [ $checker = 0 ] && [ $old = 1 ] && checks+=("bash tests/transpile/run.sh $ymm")
# the linter runs the strict checker on every file and the checker may rewrite the program (an int argument made a float): the VM tests run for it too
[ $vm = 0 ] && [ $checker = 1 ] && checks+=("bash tests/run.sh $ymm")
[ $vm = 0 ] && [ $checker = 0 ] && { [ $old = 1 ] || [ $native = 1 ] || [ $strict_tests = 1 ]; } && checks+=("bash tests/strict/run.sh $ymm")
[ $vm = 1 ] || [ $checker = 1 ] && checks+=("nice python3 scripts/strict_examples_check.py -j $jobs --all")
[ $vm = 1 ] || [ $native = 1 ] && checks+=("nice python3 scripts/strict_native_all.py build/strict_native_all -j $jobs")
# VM against strict native on generated programs (they found what the suites missed: set/dict copy order, 2026-12-12)
[ $vm = 1 ] || [ $native = 1 ] && checks+=("rm -rf build/fuzz_check && for m in plain --classes --errors --dicts --tuples; do nice python3 scripts/strict_fuzz.py \$( [ \$m = plain ] || echo \$m ) --seed 4242 --count 60 --out build/fuzz_check/\${m#--} >/dev/null || exit 1; done && nice python3 scripts/transpile_check.py --ymm $ymm -j $jobs --strict build/fuzz_check")
[ $vm = 1 ] || [ $old = 1 ] && checks+=("nice python3 scripts/transpile_check.py --ymm $ymm -j $jobs --fail --json build/corpus.json \"example programs\" \"$book\"/examples/ch*")

echo "changed since $base: $(echo "$changed" | wc -l) files (vm=$vm old-transpiler=$old checker=$checker native=$native strict-tests=$strict_tests)"
[ ${#checks[@]} = 0 ] && { echo "no program output can change: no checks needed"; exit 0; }
if [ $dry = 1 ]; then printf '== %s\n' "${checks[@]}"; exit 0; fi
# two lanes, half the cores each: the corpus (the longest) alone, the other checks one after another.
# All at once with every check on all cores overloaded the machine (load 800, 2026-12-17).
logs="$here/build/tmp/checks_for_change"; rm -rf "$logs"; mkdir -p "$logs"
half=$(( jobs / 2 > 0 ? jobs / 2 : 1 ))
lane() { # indexes of the checks to run in order
	for i in "$@"; do
		YMM_JOBS=$half YMM_TEST_JOBS=$half bash -c "${checks[$i]//-j $jobs/-j $half}" > "$logs/$i.log" 2>&1
		echo $? > "$logs/$i.rc"
	done
}
corpus=() rest=()
for i in "${!checks[@]}"; do case "${checks[$i]}" in *corpus.json*) corpus+=($i) ;; *) rest+=($i) ;; esac; done
lane "${corpus[@]}" & p1=$!
lane "${rest[@]}" & p2=$!
trap 'kill $p1 $p2 2>/dev/null; exit 130' INT TERM
wait
fail=0
for i in "${!checks[@]}"; do
	echo "== ${checks[$i]}"
	tail -4 "$logs/$i.log"
	[ "$(cat "$logs/$i.rc" 2>/dev/null)" = 0 ] || { echo "FAILED: ${checks[$i]} (log: $logs/$i.log)"; fail=1; }
done
exit $fail
