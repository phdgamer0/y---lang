#!/usr/bin/env bash
# Regression tests for ymm.
#  1. runs every tests/*.ymm and compares its output (and exit code) with <name>.expected
#  2. compiles it with -c (.ymc) and -c -h (.yb) and checks both give the same result as the source
#     (only the error excerpt differs: compiled files have no source text to quote)
# A test whose first line contains "~ no-compile" must instead be rejected by -c.
#
# usage: tests/run.sh [path/to/ymm] [--update]   (--update rewrites the .expected files)
set -u
export YMM_NO_FALLBACK=1 # strict C++ that does not compile is a failure here, not a build with the older backend
here="$(cd "$(dirname "$0")" && pwd)"
ymm="${1:-$here/../build/release/ymm}"
[ -f "$ymm" ] || ymm="$ymm.exe"
[ -x "$ymm" ] || { echo "ymm binary not found: $ymm"; exit 1; }
ymm="$(cd "$(dirname "$ymm")" && pwd)/$(basename "$ymm")"
update=0
[ "${2:-}" = "--update" ] && update=1

headc() { [ "$1" -gt 0 ] && head -c "$1" || :; } # BSD head (macOS) refuses -c 0
# Dicts and sets iterate in insertion order (include/ylang/ordtable.hpp) on every platform, so outputs compare exactly.
same() { [ "$1" = "$2" ]; }
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT
mkdir "$work/no-yenv"; export YENV_HOME="$work/no-yenv" # an installed library replaces the built-in module of its name (json): the tests are about the built-in one
cp "$here"/*.ymm "$work"/
cp -r "$here/macros_data" "$work"/ # files the macro tests paste (<<import>>) or engrave
cp -r "$here/modules_data" "$work"/ # the modules the module_* tests import (docs/modules.md)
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
	cp -r "$work/macros_data" "$work/modules_data" .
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
# YMM_SLOT: a command in front of each test that waits for a free core (scripts/slot.c)
jobs="${YMM_TEST_JOBS:-$(nproc 2>/dev/null || sysctl -n hw.ncpu 2>/dev/null || echo 4)}"
mkdir -p "$work/res"
ls *.ymm | xargs -P "$jobs" -I{} ${YMM_SLOT:-} bash -c 'one "$1" > "$work/res/$1.txt" 2>&1; n="${1%.ymm}"; find "$work/t/$n" -mindepth 1 ! -name "$n.*" -delete 2>/dev/null; true' _ {} # drop the copies of the other tests at once: ~190,000 files per run used up the inodes of /tmp when several checkouts tested together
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
# D172: `import f from "m.ymm"` finds the module next to the importing file when the program is started from another folder
# (plain and strict, source and .ymc); --quiet and YMM_QUIET drop the "Program finished" line, which goes to stderr
impd="$(mktemp -d)"; mkdir -p "$impd/sub" "$impd/cwd"
printf 'define function f(): { return 41 }\n' > "$impd/sub/m.ymm"
printf 'import f from "m.ymm"\ndefine function main(): {\n   println(f() + 1)\n}\n' > "$impd/sub/prog.ymm"
printf '#mode=strict\ndefine function f() -> int: { return 41 }\n' > "$impd/sub/sm.ymm"
printf '#mode=strict\nimport f from "sm.ymm"\ndefine function main() -> int: {\n   println(f() + 1)\n   return 0\n}\n' > "$impd/sub/sprog.ymm"
(cd "$impd/sub" && "$ymm" -c prog.ymm >/dev/null 2>&1)
for prog in prog sprog; do
	if [ "$(cd "$impd/cwd" && $to "$ymm" --quiet "$impd/sub/$prog.ymm" 2>&1 </dev/null)" != 42 ]; then
		echo "FAIL imports: $prog.ymm started from another folder does not find its module"; fail=$((fail + 1))
	else pass=$((pass + 1)); fi
done
if [ "$(cd "$impd/cwd" && $to "$ymm" --quiet "$impd/sub/prog.ymc" 2>&1 </dev/null)" != 42 ]; then
	echo "FAIL imports: a .ymc does not find its module"; fail=$((fail + 1))
else pass=$((pass + 1)); fi
if [ -n "$($to "$ymm" --quiet "$impd/sub/prog.ymm" 2>&1 >/dev/null </dev/null)" ] || [ -n "$(YMM_QUIET=1 $to "$ymm" "$impd/sub/prog.ymm" 2>&1 >/dev/null </dev/null)" ] ||
	[ "$($to "$ymm" "$impd/sub/prog.ymm" 2>/dev/null </dev/null)" != 42 ] || ! $to "$ymm" "$impd/sub/prog.ymm" 2>&1 >/dev/null </dev/null | grep -q "^Program finished successfully in "; then
	echo "FAIL driver: the finished line should go to stderr, and --quiet / YMM_QUIET should drop it"; fail=$((fail + 1))
else pass=$((pass + 1)); fi
rm -rf "$impd"
# `#module` files (docs/modules.md): checked and compiled on their own, never run or built as a program
modd="$(mktemp -d)"
cp "$here/modules_data/mod_geo.ymm" "$modd/mod_geo.ymm"
printf '#module\ndefine function main(): { }\n' > "$modd/mainmod.ymm"
printf '#module other\n#public:\ndefine function f(): { return 1 }\n' > "$modd/wrongname.ymm"
printf '#public:\ndefine function f(): { return 1 }\n' > "$modd/plainsec.ymm"
printf '#module\n#module\n' > "$modd/twice.ymm"
mrun="$(cd "$modd" && $to "$ymm" mod_geo.ymm 2>&1 </dev/null; echo "rc=$?")"
if ! printf '%s' "$mrun" | grep -q "cannot be run as a program" || printf '%s' "$mrun" | grep -q "rc=0"; then
	echo "FAIL modules: running a #module file should be refused"; fail=$((fail + 1))
else pass=$((pass + 1)); fi
if ! (cd "$modd" && $to "$ymm" -c mod_geo.ymm >/dev/null 2>&1 </dev/null) || [ ! -f "$modd/mod_geo.ymc" ]; then
	echo "FAIL modules: -c should compile a #module file"; fail=$((fail + 1))
elif ! (cd "$modd" && $to "$ymm" mod_geo.ymc 2>&1 </dev/null | grep -q "compiled from a module"); then
	echo "FAIL modules: a compiled module should not run"; fail=$((fail + 1))
else pass=$((pass + 1)); fi
for pair in "mainmod:a module has no main()" "wrongname:is named 'other'" "plainsec:need a '#module' file" "twice:already marked"; do
	if ! (cd "$modd" && $to "$ymm" "${pair%%:*}.ymm" 2>&1 </dev/null | grep -q "${pair#*:}"); then
		echo "FAIL modules: ${pair%%:*}.ymm should report '${pair#*:}'"; fail=$((fail + 1))
	else pass=$((pass + 1)); fi
done
if [ -z "${YMM_NO_TRANSPILE:-}" ] && command -v g++ >/dev/null 2>&1; then
	if (cd "$modd" && $to "$ymm" -t mod_geo.ymm 2>&1 </dev/null | grep -q "cannot be built as a program") && ! (cd "$modd" && $to "$ymm" -t mod_geo.ymm >/dev/null 2>&1 </dev/null); then pass=$((pass + 1))
	else echo "FAIL modules: -t should refuse a #module file"; fail=$((fail + 1)); fi
fi
rm -rf "$modd"
# D172: System.stdin with input piped in (the programs of tests/*.ymm run with an empty stdin)
if [ "$(printf 'first\nsecond\nthird\nfourth\n' | $to "$ymm" --quiet "$here/stdin_streams/std_streams_in.ymm" 2>&1; echo "rc=$?")" != "$(cat "$here/stdin_streams/std_streams_in.expected")" ]; then
	echo "FAIL driver: System.stdin with piped input differs from stdin_streams/std_streams_in.expected"; fail=$((fail + 1))
else pass=$((pass + 1)); fi
# --int-overflow=raise|wrap: native code only (a plain int that leaves 64 bits raises OverflowError / wraps); needs a C++ compiler, so it is skipped without one
if [ -z "${YMM_NO_TRANSPILE:-}" ] && command -v g++ >/dev/null 2>&1; then # YMM_NO_TRANSPILE: the MSVC job (its ymm refuses -t)
	iot="$(mktemp -d)"
	for mode in raise wrap; do
		if $to "$ymm" --int-overflow=$mode -t "$here/int_overflow/int_overflow.ymm" -o "$iot/io_$mode" >/dev/null 2>&1 </dev/null && [ "$("$iot/io_$mode" 2>&1 </dev/null)" = "$(cat "$here/int_overflow/int_overflow.$mode.expected")" ]; then pass=$((pass + 1))
		else echo "FAIL driver: --int-overflow=$mode output differs"; fail=$((fail + 1)); fi
	done
	rm -rf "$iot"
fi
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
# float-int-lookup (W0052): `ymm fix` writes the float for an int literal and leaves the other uses; nothing of the literals is left afterwards
fl="$(mktemp -d)"
cp "$here/lint_float_int_lookup.ymm" "$fl/f.ymm"
$to "$ymm" fix "$fl/f.ymm" >/dev/null 2>&1
left="$($to "$ymm" "$fl/f.ymm" 2>&1 </dev/null | grep -c 'float-int-lookup')"
if [ "$left" != 1 ] || ! grep -q 'fs.contains(1.0), fs.contains(n), fs.count(2.0), 1.0 is in fs, 2.0 is not in st' "$fl/f.ymm"; then
	echo "FAIL float-int-lookup fix: $left left"; grep -n 'fs.contains(1' "$fl/f.ymm" | head -2; fail=$((fail + 1))
else pass=$((pass + 1)); fi
rm -rf "$fl"
# ymm -D NAME[=value] and ymm.json "defines" feed <<ifdef>> / <<if>>
defdir="$(mktemp -d)"
cp "$here/macros_data/define_demo.ymm" "$defdir/d.ymm"
d0="$($to "$ymm" "$defdir/d.ymm" 2>&1 </dev/null | grep -c 'FOO\|fast\|slow')"
d1="$($to "$ymm" -D FOO -D LV=3 -DMODE=fast "$defdir/d.ymm" 2>&1 </dev/null | head -2 | tr '\n' ' ')"
d2="$($to "$ymm" -D LV=1 -D MODE=fast "$defdir/d.ymm" 2>&1 </dev/null | head -1)"
printf '{"defines": {"FOO": true, "LV": 5, "MODE": "fast"}}\n' > "$defdir/ymm.json"
d3="$($to "$ymm" "$defdir/d.ymm" 2>&1 </dev/null | head -2 | tr '\n' ' ')"
d4="$($to "$ymm" -D LV=1 "$defdir/d.ymm" 2>&1 </dev/null | head -2 | tr '\n' ' ')"
d1="${d1//$'\r'/}"; d2="${d2//$'\r'/}"; d3="${d3//$'\r'/}"; d4="${d4//$'\r'/}" # Windows prints CRLF
if [ "$d0" = 0 ] && [ "$d1" = "FOO fast 3 " ] && [ "$d2" = "slow 1" ] && [ "$d3" = "FOO fast 5 " ] && [ "$d4" = "FOO slow 1 " ]; then pass=$((pass + 1))
else echo "FAIL macros -D: [$d0] [$d1] [$d2] [$d3] [$d4]"; fail=$((fail + 1)); fi
rm -rf "$defdir"
# the REPL: no -> None after print, strings quoted, `x +` continues on the next line
repl="$(printf 'let x = 5\nprintln("hi")\n"s"\nx +\n3\nexit\n' | $to "$ymm" 2>&1 | tr -d '\r' | tail -n +5)"
if [ "$repl" != "$(printf 'hi\n-> "s"\n-> 8\nExiting the interactive shell...')" ]; then
	echo "FAIL repl: unexpected echo:"; echo "$repl" | head -8; fail=$((fail + 1))
else pass=$((pass + 1)); fi
# the REPL waits for a closing bracket, but one inside a string, an f-string or a comment is no bracket
repl="$(printf 'println("(")\nprintln("a [") ~ (\nprintln(\n"b")\nexit\n' | $to "$ymm" 2>&1 | tr -d '\r' | tail -n +5)"
if [ "$repl" != "$(printf '(\na [\nb\nExiting the interactive shell...')" ]; then
	echo "FAIL repl brackets:"; echo "$repl" | head -8; fail=$((fail + 1))
else pass=$((pass + 1)); fi
# --deterministic=A..B runs every seed; an argument of the script that looks the same is the script's
detd="$(mktemp -d)"
printf 'import System\ndefine function main(): { if System.Args()[1:] !== ["--deterministic=7", "x"]: { throw ValueError(System.Args()) } }\n' > "$detd/d.ymm"
det="$($to "$ymm" --quiet --deterministic=1..2 "$detd/d.ymm" --deterministic=7 x 2>&1 </dev/null | tr -d '\r')"
if [ "$det" = "seeds 1..2: all passed" ]; then pass=$((pass + 1))
else echo "FAIL deterministic range with script arguments: $det"; fail=$((fail + 1)); fi
rm -rf "$detd"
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
	# a strict program that the strict native backend does not take: one line says why and where, --quiet does not
	printf '#mode=strict\ndefine function main() -> None: {\n   let const t: tuple[int, list[int]] = (1, [2])\n   println(t)\n}\n' > fallb.ymm
	if "$ymm" --emit-cpp --strict-report fallb.ymm -o /dev/null 2>&1 </dev/null | grep -q '^strict-native: no'; then # pick another program once the backend takes this one
		"$ymm" -t fallb.ymm -o fallb.bin 2>&1 >/dev/null </dev/null | grep -q "^note: fallb.ymm:3:4: the strict native backend does not take this program (" || chk "-t does not say that it falls back to the older backend"
		"$ymm" --quiet -t fallb.ymm -o fallb.bin 2>&1 >/dev/null </dev/null | grep -q "strict native backend" && chk "--quiet -t still prints the fallback note"
	else chk "fallb.ymm is native now: the fallback note needs another program"; fi
	# nothing the VM runs is refused any more (imports of user files work), so -t refusing means: an error in the source fails cleanly
	printf 'define function main(): { let x = 1 + }\n' > tclass.ymm
	out="$("$ymm" -t tclass.ymm 2>&1)"; rc=$?
	{ [ $rc = 1 ] && echo "$out" | grep -q "SyntaxError" && [ ! -e tclass ] && [ ! -e tclass.cpp ]; } || chk "-t on a source with an error: rc=$rc"
	# `x is in [constants]` whose constant is an int: refused when the file is loaded (it was read as a list: a crash)
	printf 'define function main(): { let x = 2\n println(x is in [1, 2, 3]) }\n' > isin.ymm
	"$ymm" -c -h isin.ymm >/dev/null 2>&1; sed 's/IS_IN_CONST 0 1 0/IS_IN_CONST 0 0 0/' isin.yb > isin2.yb
	{ "$ymm" isin.yb 2>/dev/null | grep -q true && ! cmp -s isin.yb isin2.yb && "$ymm" isin2.yb 2>&1 | grep -q "IS_IN_CONST has the wrong type"; } || chk "IS_IN_CONST on a constant that is not a collection"
	if [ "$(uname)" = Linux ] && ! grep -qa __asan_init "$ymm"; then # out of memory: a message and status 1, no abort
		printf 'define function main(): { let xs = [] for i in 0..1000000000 do: { xs.append(f"item number {i} with a longer text") } }\n' > oom.ymm
		out="$(ulimit -v 600000; $to "$ymm" oom.ymm 2>&1 </dev/null)"; rc=$?
		{ [ $rc = 1 ] && echo "$out" | grep -q 'error\[MemoryError\]: out of memory'; } || chk "out of memory rc=$rc: $out"
	fi
	# a corrupt or hand-edited compiled file is refused before it runs; it never crashes the VM (fixed seed, so it is repeatable).
	# the long version of this is scripts/fuzz_compiled.py
	crashes=0 runs=0
	# a crash is rare and depends on the work folder's random name (the path is inside the file), so print the exact bytes: `base64 -d | gzip -d > x.ymc`
	# a changed instruction can also turn a loop into an endless one that starts tasks until the system kills it (rc 137): a legal program, no crash, so
	# memory is capped (not for a sanitizer build, which reserves terabytes of address space; macOS has no `ulimit -v`)
	cap=4000000; grep -qa __asan_init "$ymm" && cap=unlimited
	mutant() { (ulimit -v $cap 2>/dev/null; exec $to "$ymm" "$1" >/dev/null 2>&1 </dev/null); }
	crashed() { crashes=$((crashes + 1)); again=0; for _ in $(seq 1 20); do mutant "$1"; [ $? -ge 128 ] && again=$((again + 1)); done
		echo "crash rc=$rc on $t #$n (${1##*.}), again $again/20: $(gzip -c "$1" | base64 | tr -d '\n')"
		(ulimit -v $cap 2>/dev/null; exec $to "$ymm" "$1" 2>&1 </dev/null) | tail -c 300; echo; }
	RANDOM=20240607
	cp "$here/concurrency/priority_det.ymm" . # a program with tasks: other instructions and helpers than the rest
	for t in feature_basics feature_class feature_exceptions bugfix_compiler_try typed_functions feature_collections priority_det; do
		"$ymm" -c $t.ymm >/dev/null 2>&1 && "$ymm" -c -h $t.ymm >/dev/null 2>&1 || chk "cannot compile $t"
		size=$(wc -c < $t.ymc)
		for n in $(seq 1 60); do
			cp $t.ymc mut.ymc
			for k in 1 2 3; do
				[ $((RANDOM % 3)) = 0 ] || [ $k = 1 ] || continue
				printf "$(printf '\\%03o' $((RANDOM % 256)))" | dd of=mut.ymc bs=1 seek=$(( (RANDOM * 32768 + RANDOM) % size )) conv=notrunc 2>/dev/null
			done
			[ $((n % 10)) = 0 ] && headc $(( (RANDOM * 32768 + RANDOM) % size )) < mut.ymc > mut2.ymc && mv mut2.ymc mut.ymc
			mutant mut.ymc; rc=$?
			runs=$((runs + 1)); [ $rc -ge 128 ] && [ $rc != 137 ] && crashed mut.ymc
			lines=$(wc -l < $t.yb)
			sed "$(( RANDOM % lines + 1 ))s/[0-9][0-9]*/$((RANDOM % 70000))/" $t.yb > mut.yb
			mutant mut.yb; rc=$?
			runs=$((runs + 1)); [ $rc -ge 128 ] && [ $rc != 137 ] && crashed mut.yb
		done
	done
	[ $crashes = 0 ] || chk "$crashes of $runs mutated compiled files crashed ymm"
	# tasks that start other tasks and never end: out of stacks the program ends with an error, not with an abort
	if [ $cap != unlimited ] && [ "$(uname -s)" = Linux ]; then
		printf 'define function g(): { spawn detached<<g()>>\n spawn detached<<g()>>\n sleep(100) }\ndefine function main(): { g() }\n' > manytasks.ymm
		out="$(ulimit -v 2000000; ulimit -c 0; $to "$ymm" --quiet manytasks.ymm 2>&1 </dev/null)"; rc=$?
		{ [ $rc = 1 ] && echo "$out" | grep -q 'MemoryError'; } || chk "endless tasks: rc=$rc $(echo "$out" | tail -n 2)"
	fi
	# a handcrafted bad file: a stack underflow is caught by the verifier
	printf 'define function main(): {\n let x = 1\n println(x + 2)\n}\n' > vf.ymm
	"$ymm" -c -h vf.ymm >/dev/null 2>&1
	sed 's/CONSTANT 0 @2:10/POP @2:10/' vf.yb > vfbad.yb
	out="$("$ymm" vfbad.yb 2>&1 </dev/null)"; rc=$?
	{ [ $rc = 1 ] && echo "$out" | grep -q "cannot load vfbad.yb: corrupt bytecode"; } || chk "stack underflow in a .yb not refused: rc=$rc $out"
	for op in BREAK CONTINUE SKIP; do # the early-exit marks fall through: code ending in one ran past its end (a crash the mutation test above hit once in ~14,000 runs)
		sed "s/RETURN @1:1/$op @1:1/" vf.yb > vfend.yb
		out="$("$ymm" vfend.yb 2>&1 </dev/null)"; rc=$?
		{ [ $rc = 1 ] && echo "$out" | grep -q "cannot load vfend.yb: corrupt bytecode.*leaves the code"; } || chk "code ending in $op not refused: rc=$rc $out"
	done
	# more than 255 items in one expression: an ordinary error, in every form (calls, lists and nested ones used to abort the process)
	items="$(seq 1 300 | sed 's/.*/y/' | paste -sd, -)"; pairs="$(seq 1 300 | sed 's/.*/&:y/' | paste -sd, -)"; holes="$(seq 1 300 | sed 's/.*/{y}/' | tr -d '\n')"
	for big in "f($items)" "println([$items])" "[$items]" "{$items}" "($items)" "{$pairs}" "<$items>" "[1].append($items)" "f\"$holes\"" "f([$items])" "f(f($items))"; do
		printf 'define function f(*a): { return length(a) }\ndefine function main(): {\n let y = 1\n let x = %s\n println(1)\n}\n' "$big" > big300.ymm
		out="$("$ymm" big300.ymm 2>&1 </dev/null)"; rc=$?
		{ [ $rc = 1 ] && echo "$out" | grep -q '^error\[E.*limit 255'; } || chk "300 items in $(echo "$big" | cut -c1-14)..: rc=$rc $(echo "$out" | head -2 | cut -c1-150)"
	done
	# the transpiler runs `finally` for return/break/continue too, with the VM's output
	if command -v cmake >/dev/null && [ -z "${YMM_NO_TRANSPILE:-}" ]; then
		cp bugfix_compiler_try.ymm ttry.ymm
		tout="$("$ymm" -t ttry.ymm 2>&1 </dev/null)" && { [ -x ./ttry ] || [ -x ./ttry.exe ]; } || chk "-t cannot build bugfix_compiler_try: $(echo "$tout" | tail -25)"
		if [ -x ./ttry ] || [ -x ./ttry.exe ]; then
			diff <(./ttry 2>/dev/null </dev/null | tr -d "\r") <("$ymm" ttry.ymm 2>/dev/null </dev/null | grep -v "^Program finished" | tr -d "\r") >/dev/null || chk "transpiled try/finally output differs from the VM"
		fi
	fi
	# an error from a compiled file quotes the source line while the source is unchanged
	"$ymm" $f.ymc 2>&1 </dev/null | grep -q "^[0-9 ]*| .*throw" || chk "no source line quoted from .ymc"
	pass=$((pass + 1)); fail=$((fail + fails))
fi

# transpiler: every program of tests/transpile is emitted, built natively and must print its .expected text (tests/transpile/run.sh, about 45 s on 12 cores)
if [ $update = 0 ]; then
	# the sub-suites at once: each one alone leaves cores idle in its serial parts (CI time was mostly these, one after another)
	subs=()
	[ -z "${YMM_NO_TRANSPILE:-}" ] && command -v python3 >/dev/null && command -v c++ >/dev/null && subs+=("transpile check|$here/transpile/run.sh")
	subs+=("strict mode|$here/strict/run.sh" "depth limit|$here/depth_limit.sh" "rulings2_shell|$here/rulings2_shell.sh" "example programs|$here/../example programs/run_examples.sh")
	for i in "${!subs[@]}"; do
		( bash "${subs[$i]#*|}" "$ymm" > "$work/sub$i.log" 2>&1; echo $? > "$work/sub$i.rc" ) &
	done
	wait
	for i in "${!subs[@]}"; do
		if [ "$(cat "$work/sub$i.rc" 2>/dev/null)" = 0 ]; then
			pass=$((pass + 1))
		else
			echo "FAIL ${subs[$i]%%|*}:"; grep -v '^ok' "$work/sub$i.log" | tail -15; fail=$((fail + 1))
		fi
	done
fi
[ $update = 1 ] && echo "updated expected output for $pass tests"
echo "$pass passed, $fail failed"
[ $fail = 0 ]
