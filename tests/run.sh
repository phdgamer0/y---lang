#!/usr/bin/env bash
# Regression tests for ymm.
#  1. runs every tests/*.ymm and compares its output (and exit code) with <name>.expected
#  2. compiles it with -c (.ymc) and -c -h (.yb) and checks both give the same result as the source
#     (only the error excerpt differs: compiled files have no source text to quote)
# A test whose first line contains "~ no-compile" must instead be rejected by -c.
#
# usage: tests/run.sh [path/to/ymm] [--update]   (--update rewrites the .expected files)
set -u
here="$(cd "$(dirname "$0")" && pwd)"
ymm="${1:-$here/../build/release/ymm}"
[ -f "$ymm" ] || ymm="$ymm.exe"
[ -x "$ymm" ] || { echo "ymm binary not found: $ymm"; exit 1; }
ymm="$(cd "$(dirname "$ymm")" && pwd)/$(basename "$ymm")"
update=0
[ "${2:-}" = "--update" ] && update=1

headc() { [ "$1" -gt 0 ] && head -c "$1" || :; } # BSD head (macOS) refuses -c 0
# The iteration order of dicts and sets is the standard library's (unordered_map): libc++ (macOS) orders them differently from libstdc++,
# which the .expected files record (MSVC's too: the CI job sets YMM_UNORDERED_DIFFERS). On macOS an output that differs from the expected one only in the order of its characters passes.
same() {
	[ "$1" = "$2" ] && return 0
	[ "$(uname)" = Darwin ] || [ -n "${YMM_UNORDERED_DIFFERS:-}" ] || return 1
	[ "$(printf %s "$1" | fold -w1 | sort | tr -d '\n')" = "$(printf %s "$2" | fold -w1 | sort | tr -d '\n')" ]
}
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT
cp "$here"/*.ymm "$work"/
cp -r "$here/macros_data" "$work"/ # files the macro tests paste (<<import>>) or engrave
for n in ${YMM_TEST_SKIP:-}; do rm -f "$work/$n.ymm"; done # programs a platform cannot run (the MSVC CI job lists them with the reason)
cd "$work"

# stable text: no timings, colors, CR or file extensions
esc="$(printf '\033')" cr="$(printf '\r')" # literal chars: BSD sed (macOS) has no \x1b, \r or \b
norm() { sed -E "s/in [0-9.e+-]+ seconds/in X seconds/; s/${esc}\[[0-9;]*m//g; s/${cr}\$//; s/\.(ymm|ymc|yb)([^A-Za-z0-9_]|\$)/.Y\2/g"; }
# drop what only a run from source can print: quoted source lines ("12 | code", "   | ^^^") and lint
# warnings (whole blocks up to their blank line, and the "warning: file (N warnings)" summary)
no_trace() { awk '/^warning\[/ { skip = 1 } skip { if ($0 == "") skip = 0; next } /^warning: / { next } /^ *[0-9]* \|/ { next } { print }'; }
to=""; command -v timeout >/dev/null && to="timeout 60" # macOS has no timeout by default
run() { $to "$ymm" "$@" </dev/null 2>&1; echo "rc=$?"; }

# one test, in a folder of its own (tests write files next to themselves, so parallel runs must not share one);
# prints its messages, then a last line PASS or FAIL
one() {
	f=$1 name=${1%.ymm}
	mkdir -p "$work/t/$name" && cd "$work/t/$name" || { echo FAIL; return; }
	cp -l "$work"/*.ymm . 2>/dev/null || cp "$work"/*.ymm . # helper modules sit next to the tests
	cp -r "$work/macros_data" .
	out="$(run "$f" | norm)"
	if [ $update = 1 ]; then
		printf '%s\n' "$out" > "$here/$name.expected"
	elif ! same "$out" "$(norm < "$here/$name.expected")"; then # norm: git may check out CRLF on Windows
		echo "FAIL $name: output differs from $name.expected"
		diff <(printf '%s\n' "$out") <(norm < "$here/$name.expected") | head -8
		echo FAIL; return
	fi

	if head -1 "$f" | grep -q '~ no-compile'; then
		if "$ymm" -c "$f" >/dev/null 2>&1; then
			echo "FAIL $name: -c should reject this program"; echo FAIL; return
		fi
		echo PASS; return
	fi

	for mode in ymc yb; do
		flags="-c"; [ $mode = yb ] && flags="-c -h"
		if ! "$ymm" $flags "$f" >/dev/null 2>&1; then
			echo "FAIL $name: ymm $flags failed"; echo FAIL; return
		fi
		compiled="$(run "$name.$mode" | norm | no_trace)"
		if [ "$compiled" != "$(printf '%s\n' "$out" | no_trace)" ]; then
			echo "FAIL $name: .$mode output differs from source"
			diff <(printf '%s\n' "$compiled") <(printf '%s\n' "$out" | no_trace) | head -8
			echo FAIL; return
		fi
	done
	echo PASS
}
export -f one run norm no_trace same
export ymm update here work to esc cr
jobs="${YMM_TEST_JOBS:-$(nproc 2>/dev/null || sysctl -n hw.ncpu 2>/dev/null || echo 4)}"
mkdir -p "$work/res"
ls *.ymm | xargs -P "$jobs" -I{} bash -c 'one "$1" > "$work/res/$1.txt" 2>&1' _ {}
pass=0 fail=0
for f in *.ymm; do # report in name order, as the sequential loop did
	name="${f%.ymm}"
	sed '$d' "$work/res/$f.txt"
	if [ "$(tail -1 "$work/res/$f.txt")" = PASS ]; then pass=$((pass + 1)); else fail=$((fail + 1)); fi
	cp "$work/t/$name/$name.ymc" "$work/t/$name/$name.yb" . 2>/dev/null # the checks below reuse them
done

# driver flags that need no file: --version, --help, -h alone; -h without -c is still refused
for flags in "--version" "--help" "-h"; do
	if ! $to "$ymm" $flags </dev/null 2>&1 | grep -q "^y-- "; then
		echo "FAIL driver: ymm $flags does not print the version"; fail=$((fail + 1))
	else pass=$((pass + 1)); fi
done
if $to "$ymm" -h bugfix_diag_misc.ymm >/dev/null 2>&1; then
	echo "FAIL driver: ymm -h file.ymm (without -c) should be refused"; fail=$((fail + 1))
else pass=$((pass + 1)); fi
# ymm explain: codes, names and numeric codes all reach the same page; unknown ones fail with a suggestion
for what in E0012 NameError 3010000 W0018 truthiness-comparison; do
	if ! $to "$ymm" explain $what </dev/null 2>&1 | grep -q "^[EW][0-9][0-9][0-9][0-9]: "; then
		echo "FAIL explain: ymm explain $what"; fail=$((fail + 1))
	else pass=$((pass + 1)); fi
done
if $to "$ymm" explain NameErorr >/dev/null 2>&1 || ! $to "$ymm" explain NameErorr 2>&1 | grep -q "did you mean 'NameError'"; then
	echo "FAIL explain: unknown name should fail with a suggestion"; fail=$((fail + 1))
else pass=$((pass + 1)); fi
# --release: every warning is an error (and says so); without it the same program runs
if $to "$ymm" --release closure_unmutated_ref.ymm >/dev/null 2>&1 </dev/null || ! $to "$ymm" --release closure_unmutated_ref.ymm 2>&1 </dev/null | grep -q "an error because of --release"; then
	echo "FAIL driver: --release should turn warnings into errors"; fail=$((fail + 1))
else pass=$((pass + 1)); fi
if ! $to "$ymm" closure_unmutated_ref.ymm >/dev/null 2>&1 </dev/null; then
	echo "FAIL driver: the same program without --release should run"; fail=$((fail + 1))
else pass=$((pass + 1)); fi
# every error type and lint has a written explanation
missing="$($to "$ymm" explain | grep -o "^  [EW][0-9]*" | while read -r code; do [ "$($to "$ymm" explain $code | wc -l)" -gt 5 ] || echo $code; done | tr '\n' ' ')"
if [ -n "$missing" ]; then
	echo "FAIL explain: no text for $missing"; fail=$((fail + 1))
else pass=$((pass + 1)); fi
# ymm fix: applies the suggestions, the result has none left and still runs the same
fixdir="$(mktemp -d)"
printf 'define function main(): {\n   let s = "abc"\n   let n = 2\n   let t = s.upper()\n   if n == 2 && n != 5: { println(s, t, f"done") }\n   let unused = 1\n}\n' > "$fixdir/f.ymm"
$to "$ymm" fix --dry-run "$fixdir/f.ymm" >/dev/null 2>&1; cp "$fixdir/f.ymm" "$fixdir/dry.ymm"
$to "$ymm" fix "$fixdir/f.ymm" >/dev/null 2>&1
if [ "$(cat "$fixdir/f.ymm")" != "$(printf 'define function main(): {\n   let const s = "abc"\n   let const n = 2\n   let const t = ($s).upper()\n   if n === 2 & n !== 5: { println(s, t, "done") }\n   let _unused = 1\n}')" ] ||
	! grep -q 'n == 2 &&' "$fixdir/dry.ymm" || [ "$($to "$ymm" fix "$fixdir/f.ymm")" != "f.ymm: nothing to fix" ] ||
	[ "$($to "$ymm" "$fixdir/f.ymm" 2>&1 </dev/null | head -1)" != "abc ABC done" ]; then
	echo "FAIL fix: unexpected result:"; cat "$fixdir/f.ymm"; fail=$((fail + 1))
else pass=$((pass + 1)); fi
rm -rf "$fixdir"
# removed-file-name (W0045) goes by the inferred type of the receiver: handles from functions, lists and fields get it, a user class
# with Read / Write / Open never does, and a file whose types are broken (a list of files that also gets a user object) is left alone
cp "$here/lint/removed_file_name.ymm" "$here/lint/removed_file_name_mixed.ymm" "$work/"
got="$($to "$ymm" fix --dry-run removed_file_name.ymm 2>&1 | grep removed-file-name | sed 's/^removed_file_name.ymm://' | sort -n)"
mixed="$($to "$ymm" fix --dry-run removed_file_name_mixed.ymm 2>&1)"
if [ "$got" != "$(norm < "$here/lint/removed_file_name.expected")" ] || [ "$mixed" != "removed_file_name_mixed.ymm: nothing to fix" ]; then
	echo "FAIL removed-file-name lint:"; echo "$got"; echo "$mixed"; fail=$((fail + 1))
else pass=$((pass + 1)); fi
# ymm -D NAME[=value] and ymm.json "defines" feed <<ifdef>> / <<if>>
defdir="$(mktemp -d)"
cp "$here/macros_data/define_demo.ymm" "$defdir/d.ymm"
d0="$($to "$ymm" "$defdir/d.ymm" 2>&1 </dev/null | grep -c 'FOO\|fast\|slow')"
d1="$($to "$ymm" -D FOO -D LV=3 -DMODE=fast "$defdir/d.ymm" 2>&1 </dev/null | head -2 | tr '\n' ' ')"
d2="$($to "$ymm" -D LV=1 -D MODE=fast "$defdir/d.ymm" 2>&1 </dev/null | head -1)"
printf '{"defines": {"FOO": true, "LV": 5, "MODE": "fast"}}\n' > "$defdir/ymm.json"
d3="$($to "$ymm" "$defdir/d.ymm" 2>&1 </dev/null | head -2 | tr '\n' ' ')"
d4="$($to "$ymm" -D LV=1 "$defdir/d.ymm" 2>&1 </dev/null | head -2 | tr '\n' ' ')"
if [ "$d0" = 0 ] && [ "$d1" = "FOO fast 3 " ] && [ "$d2" = "slow 1" ] && [ "$d3" = "FOO fast 5 " ] && [ "$d4" = "FOO slow 1 " ]; then pass=$((pass + 1))
else echo "FAIL macros -D: [$d0] [$d1] [$d2] [$d3] [$d4]"; fail=$((fail + 1)); fi
rm -rf "$defdir"
# the REPL: no -> None after print, strings quoted, `x +` continues on the next line
repl="$(printf 'let x = 5\nprintln("hi")\n"s"\nx +\n3\nexit\n' | $to "$ymm" 2>&1 | tr -d '\r' | tail -n +5)"
if [ "$repl" != "$(printf 'hi\n-> "s"\n-> 8\nExiting the interactive shell...')" ]; then
	echo "FAIL repl: unexpected echo:"; echo "$repl" | head -8; fail=$((fail + 1))
else pass=$((pass + 1)); fi
# compiled-file robustness: header checks, truncated files, -t failing cleanly on an error in the source
if [ $update = 0 ]; then
	fails=0
	chk() { echo "FAIL compiled-files: $1"; fails=$((fails + 1)); }
	f=bugfix_transpiler_files
	"$ymm" -c $f.ymm >/dev/null 2>&1 && "$ymm" -c -h $f.ymm >/dev/null 2>&1 || chk "cannot compile"
	size=$(wc -c < $f.ymc)
	for cut in 0 3 7 20 $((size / 3)) $((size / 2)) $((size - 1)); do
		headc "$cut" < $f.ymc > cut.ymc
		out="$($to "$ymm" cut.ymc 2>&1 </dev/null)"; rc=$?
		{ [ $rc = 1 ] && echo "$out" | grep -q "cannot load cut.ymc"; } || chk "truncated .ymc ($cut bytes) rc=$rc: $out"
	done
	printf 'no header at all' > old.ymc
	"$ymm" old.ymc 2>&1 | grep -q "missing header" || chk "headerless .ymc accepted"
	{ printf 'YMC\032'; printf '\143\0\0\0'; } > ver.ymc
	"$ymm" ver.ymc 2>&1 | grep -q "version 99" || chk "wrong .ymc version accepted"
	grep -v '^\.version' $f.yb > nov.yb
	"$ymm" nov.yb 2>&1 | grep -q "missing '.version'" || chk "versionless .yb accepted"
	grep -q '^\.version 1' $f.yb || chk ".yb has no .version line"
	"$ymm" -t $f.ymc 2>&1 | grep -q "^FATAL ERROR: -t transpiles" || chk "-t on .ymc message"
	# nothing the VM runs is refused any more (imports of user files work), so -t refusing means: an error in the source fails cleanly
	printf 'define function main(): { let x = 1 + }\n' > tclass.ymm
	out="$("$ymm" -t tclass.ymm 2>&1)"; rc=$?
	{ [ $rc = 1 ] && echo "$out" | grep -q "SyntaxError" && [ ! -e tclass ] && [ ! -e tclass.cpp ]; } || chk "-t on a source with an error: rc=$rc"
	# a corrupt or hand-edited compiled file is refused before it runs; it never crashes the VM (fixed seed, so it is repeatable).
	# the long version of this is scripts/fuzz_compiled.py
	crashes=0 runs=0
	RANDOM=20240607
	for t in feature_basics feature_class feature_exceptions bugfix_compiler_try typed_functions feature_collections; do
		"$ymm" -c $t.ymm >/dev/null 2>&1 && "$ymm" -c -h $t.ymm >/dev/null 2>&1 || chk "cannot compile $t"
		size=$(wc -c < $t.ymc)
		for n in $(seq 1 60); do
			cp $t.ymc mut.ymc
			for k in 1 2 3; do
				[ $((RANDOM % 3)) = 0 ] || [ $k = 1 ] || continue
				printf "$(printf '\\%03o' $((RANDOM % 256)))" | dd of=mut.ymc bs=1 seek=$(( (RANDOM * 32768 + RANDOM) % size )) conv=notrunc 2>/dev/null
			done
			[ $((n % 10)) = 0 ] && headc $(( (RANDOM * 32768 + RANDOM) % size )) < mut.ymc > mut2.ymc && mv mut2.ymc mut.ymc
			$to "$ymm" mut.ymc >/dev/null 2>&1 </dev/null; rc=$?
			runs=$((runs + 1)); [ $rc -ge 128 ] && { crashes=$((crashes + 1)); cp mut.ymc "crash_${t}_$n.ymc"; }
			lines=$(wc -l < $t.yb)
			sed "$(( RANDOM % lines + 1 ))s/[0-9][0-9]*/$((RANDOM % 70000))/" $t.yb > mut.yb
			$to "$ymm" mut.yb >/dev/null 2>&1 </dev/null; rc=$?
			runs=$((runs + 1)); [ $rc -ge 128 ] && { crashes=$((crashes + 1)); cp mut.yb "crash_${t}_$n.yb"; }
		done
	done
	[ $crashes = 0 ] || chk "$crashes of $runs mutated compiled files crashed ymm"
	# a handcrafted bad file: a stack underflow is caught by the verifier
	printf 'define function main(): {\n let x = 1\n println(x + 2)\n}\n' > vf.ymm
	"$ymm" -c -h vf.ymm >/dev/null 2>&1
	sed 's/CONSTANT 0 @2:10/POP @2:10/' vf.yb > vfbad.yb
	out="$("$ymm" vfbad.yb 2>&1 </dev/null)"; rc=$?
	{ [ $rc = 1 ] && echo "$out" | grep -q "cannot load vfbad.yb: corrupt bytecode"; } || chk "stack underflow in a .yb not refused: rc=$rc $out"
	# the transpiler runs `finally` for return/break/continue too, with the VM's output
	if command -v cmake >/dev/null && [ -z "${YMM_NO_TRANSPILE:-}" ]; then
		cp bugfix_compiler_try.ymm ttry.ymm
		"$ymm" -t ttry.ymm >/dev/null 2>&1 && [ -x ./ttry ] || chk "-t cannot build bugfix_compiler_try"
		if [ -x ./ttry ]; then
			diff <(./ttry 2>/dev/null </dev/null | tr -d "\r") <("$ymm" ttry.ymm 2>/dev/null </dev/null | grep -v "^Program finished" | tr -d "\r") >/dev/null || chk "transpiled try/finally output differs from the VM"
		fi
	fi
	# an error from a compiled file quotes the source line while the source is unchanged
	"$ymm" $f.ymc 2>&1 </dev/null | grep -q "^[0-9 ]*| .*throw" || chk "no source line quoted from .ymc"
	pass=$((pass + 1)); fail=$((fail + fails))
fi

# transpiler: every program of tests/transpile is emitted, built natively and must print its .expected text (tests/transpile/run.sh, about 45 s on 12 cores)
if [ $update = 0 ] && [ -z "${YMM_NO_TRANSPILE:-}" ] && command -v python3 >/dev/null && command -v c++ >/dev/null; then
	if tc_out="$(bash "$here/transpile/run.sh" "$ymm" 2>&1)"; then
		pass=$((pass + 1))
	else
		echo "FAIL transpile check:"; echo "$tc_out" | tail -15; fail=$((fail + 1))
	fi
fi

# strict mode (#mode=strict): pragma, checks, same diagnostics from ymm / -c / --emit-cpp / -t, same output without the pragma (tests/strict/run.sh)
if [ $update = 0 ]; then
	if strict_out="$(bash "$here/strict/run.sh" "$ymm" 2>&1)"; then
		pass=$((pass + 1))
	else
		echo "FAIL strict mode:"; echo "$strict_out" | tail -15; fail=$((fail + 1))
	fi
fi

# the call depth limit (--max-depth, ymm.json, YMM_MAX_DEPTH); NATIVE=1 tests/depth_limit.sh also checks the native backends
if [ $update = 0 ]; then
	if depth_out="$(bash "$here/depth_limit.sh" "$ymm" 2>&1)"; then
		pass=$((pass + 1))
	else
		echo "FAIL depth limit:"; echo "$depth_out" | tail -15; fail=$((fail + 1))
	fi
fi

# rulings of 2026-12-14 that need a command line or separate streams (System.Args, input, warnings on stderr)
if [ $update = 0 ]; then
	if r2_out="$(bash "$here/rulings2_shell.sh" "$ymm" 2>&1)"; then
		pass=$((pass + 1))
	else
		echo "FAIL rulings2_shell:"; echo "$r2_out" | grep -v '^ok' | tail -15; fail=$((fail + 1))
	fi
fi

# a hand-written .yb with SET / DICT constants lists them the way the same literals do in a .ymm (the loader inserts last to first, as BUILD_SET / BUILD_DICT do)
if [ $update = 0 ]; then
	asm_out="$($to "$ymm" "$here/asm/dict_set_order.yb" </dev/null 2>&1 | head -1)"
	if [ "$asm_out" = "$(norm < "$here/asm/dict_set_order.expected")" ]; then
		pass=$((pass + 1))
	else
		echo "FAIL asm: dict_set_order.yb printed: $asm_out"; fail=$((fail + 1))
	fi
fi

# the example programs: each one exits 0, prints no warnings and matches its .expected file
if [ $update = 0 ]; then
	if examples_out="$(bash "$here/../example programs/run_examples.sh" "$ymm" 2>&1)"; then
		pass=$((pass + 1))
	else
		echo "FAIL example programs:"; echo "$examples_out" | head -10; fail=$((fail + 1))
	fi
fi

[ $update = 1 ] && echo "updated expected output for $pass tests"
echo "$pass passed, $fail failed"
[ $fail = 0 ]
