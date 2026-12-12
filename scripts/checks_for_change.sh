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
# the book examples sit next to the main checkout; from a worktree `..` is .claude/worktrees, so go through the common git dir
book="$(cd "$(git rev-parse --git-common-dir)/../.." && pwd)/ylang-book-work"
# program sandboxes on the real disk: the default /tmp is a small RAM disk that a full run (12 jobs) can fill
export YMM_CHECK_RUN="${YMM_CHECK_RUN:-$here/build/check_run}"
mkdir -p "$YMM_CHECK_RUN"
changed=$( { git diff --name-only "$base"...HEAD; git diff --name-only HEAD; git ls-files --others --exclude-standard; } | sort -u)
[ -n "$changed" ] || { echo "nothing changed since $base"; exit 0; }

vm=0 old=0 checker=0 native=0 strict_tests=0
while IFS= read -r f; do
	case "$f" in
	src/strict_rt.cpp | include/ylang/strict_rt.hpp | src/transpiler/strict_emit.cpp | include/ylang/strict_emit.hpp) native=1 ;;
	src/strict_* | include/ylang/strict_*) checker=1 ;;
	tests/strict/*) strict_tests=1 ;;
	tests/transpile/bench/*) ;; # benchmark programs: scripts/strict_bench.py measures them, no check reads them
	include/ylang/transpiler_runtime.hpp | src/transpiler/* | include/ylang/transpiler.hpp | tests/transpile/*) old=1 ;;
	src/* | include/* | CMakeLists.txt) vm=1 ;; # the VM, compiler, parser, objects, stdlib: everything runs on them
	tests/*.ymm | tests/*.expected | tests/run.sh) vm=1 ;;
	docs/* | book/* | report.md | *.md | strict_examples/* | scripts/*) ;; # no program output can change
	*) vm=1 ;; # unknown: be safe
	esac
done <<< "$changed"

checks=()
[ $vm = 1 ] && checks+=("bash tests/run.sh $ymm")
[ $vm = 1 ] || [ $old = 1 ] && checks+=("bash tests/transpile/run.sh $ymm")
[ $vm = 1 ] || [ $old = 1 ] || [ $checker = 1 ] || [ $native = 1 ] || [ $strict_tests = 1 ] && checks+=("bash tests/strict/run.sh $ymm" "bash tests/strict/native/run.sh $ymm")
[ $vm = 1 ] || [ $checker = 1 ] && checks+=("nice python3 scripts/strict_examples_check.py -j 4 --all")
[ $vm = 1 ] || [ $native = 1 ] && checks+=("nice python3 scripts/strict_native_all.py build/strict_native_all -j 4")
# VM against strict native on generated programs (they found what the suites missed: set/dict copy order, 2026-12-12)
[ $vm = 1 ] || [ $native = 1 ] && checks+=("rm -rf build/fuzz_check && for m in plain --classes --errors --dicts --tuples; do nice python3 scripts/strict_fuzz.py \$( [ \$m = plain ] || echo \$m ) --seed 4242 --count 60 --out build/fuzz_check/\${m#--} >/dev/null || exit 1; done && nice python3 scripts/transpile_check.py --ymm $ymm -j 4 --strict build/fuzz_check")
[ $vm = 1 ] || [ $old = 1 ] && checks+=("nice python3 scripts/transpile_check.py --ymm $ymm -j 4 --json build/corpus.json \"example programs\" \"$book\"/examples/ch*")

echo "changed since $base: $(echo "$changed" | wc -l) files (vm=$vm old-transpiler=$old checker=$checker native=$native strict-tests=$strict_tests)"
[ ${#checks[@]} = 0 ] && { echo "no program output can change: no checks needed"; exit 0; }
fail=0
for c in "${checks[@]}"; do
	echo "== $c"
	[ $dry = 1 ] && continue
	eval "$c" 2>&1 | tail -4
	[ "${PIPESTATUS[0]}" = 0 ] || { echo "FAILED: $c"; fail=1; }
done
exit $fail
