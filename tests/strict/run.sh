#!/usr/bin/env bash
# Tests of `#mode=strict` (stages S1 and S2 of docs/strict-mode-design.md).
#  ok_*.ymm   accepted: output equals <name>.expected; the same output with the pragma line stripped; the
#             compiled .ymc and .yb give it too, and a strict file's .yb remembers the mode
#  bad_*.ymm  refused: `ymm f`, `ymm -c f`, `ymm --emit-cpp f` and `ymm -t f` print the same diagnostics and
#             exit with the same status, equal to <name>.expected. A first line with "~ vm-only" marks a
#             program whose error is only found when it runs (an import of a bad module): -c and --emit-cpp must accept it.
#  mod_*.ymm  helper modules
#  types_*.ymm   `ymm --dump-types` prints exactly <name>.types
#  ported/*.ymm  real example programs rewritten in strict form: output equals <name>.expected (the original's output),
#             also without the pragma and as .ymc
#  scripts/strict_soundness.py runs over all ok_ and ported programs (the static type of every one-line `let` equals typeof at run time)
# Native build of the ok_ programs: scripts/transpile_check.py on this folder (tests/run.sh does not repeat it).
#  native/*.ymm  programs inside the subset of the native backend (stage S3): tests/strict/native/run.sh (STRICT_NATIVE=0 skips it)
#
# usage: tests/strict/run.sh [path/to/ymm] [--update]   (--update rewrites the .expected files)
set -u
export YMM_NO_FALLBACK=1 # strict C++ that does not compile is a failure here, not a build with the older backend
export YENV_HOME=/nonexistent-yenv # the libraries installed on this machine must not change the results
here="$(cd "$(dirname "$0")" && pwd)"
ymm="${1:-$here/../../build/release/ymm}"
[ -x "$ymm" ] || { echo "ymm binary not found: $ymm"; exit 1; }
ymm="$(cd "$(dirname "$ymm")" && pwd)/$(basename "$ymm")"
update=0
[ "${2:-}" = "--update" ] && update=1

work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT
mkdir "$work/src" "$work/nopragma"
cp "$here"/*.ymm "$work/src"/
for n in ${YMM_TEST_SKIP:-}; do rm -f "$work/src/$n.ymm"; done # programs a platform cannot run (the MSVC CI job lists them with the reason)
# the same programs with the pragma line blanked (line numbers stay)
for f in "$here"/*.ymm; do sed -E 's/^#mode *=.*$//' "$f" > "$work/nopragma/$(basename "$f")"; done

# same normalisation as tests/run.sh: no timings, colors, CR; extensions hidden
esc="$(printf '\033')" cr="$(printf '\r')"
norm() { sed -E "s/in [0-9.e+-]+ seconds/in X seconds/; s/${esc}\[[0-9;]*m//g; s/${cr}\$//; s/\.(ymm|ymc|yb)([^A-Za-z0-9_]|\$)/.Y\2/g"; }
# dict/set order is the library's (libc++ on macOS differs from libstdc++): there an output that differs only in character order passes
same() {
	[ "$1" = "$2" ] && return 0
	[ "$(uname)" = Darwin ] || [ -n "${YMM_UNORDERED_DIFFERS:-}" ] || return 1
	[ "$(printf %s "$1" | fold -w1 | sort | tr -d '\n')" = "$(printf %s "$2" | fold -w1 | sort | tr -d '\n')" ]
}
to=""; command -v timeout >/dev/null && to="timeout 60"
run() { $to "$ymm" "$@" </dev/null 2>&1; echo "rc=$?"; }

pass=0 fail=0
bad() { echo "FAIL $1"; fail=$((fail + 1)); }
# one ok_/bad_ test in a folder of its own (-c, -t and the "left output behind" check write next to the program,
# so parallel runs must not share one); prints its messages, then a last line PASS or FAIL
one() {
	f=$1 name=${1%.ymm}
	mkdir -p "$work/t/$name" && cd "$work/t/$name" || { echo FAIL; return; }
	cp -l "$work"/src/*.ymm . 2>/dev/null || cp "$work"/src/*.ymm . # imported helper modules sit next to the tests
	name="${f%.ymm}"
	out="$(run "$f" | norm)"
	if [ $update = 1 ]; then
		printf '%s\n' "$out" > "$here/$name.expected"; echo PASS; return
	fi
	if ! same "$out" "$(norm < "$here/$name.expected")"; then
		echo "FAIL $name: output differs from $name.expected"
		diff <(printf '%s\n' "$out") <(norm < "$here/$name.expected") | head -10
		echo FAIL; return
	fi
	case "$name" in
	ok_*)
		# the pragma changes nothing about what an accepted program does
		plain="$(cd "$work/nopragma" && run "$f" | norm)"
		if [ "$plain" != "$out" ]; then
			echo "FAIL $name: output differs without the pragma line"
			diff <(printf '%s\n' "$out") <(printf '%s\n' "$plain") | head -10
			echo FAIL; return
		fi
		ok=1
		for mode in ymc yb; do
			flags="-c"; [ $mode = yb ] && flags="-c -h"
			if ! "$ymm" $flags "$f" >/dev/null 2>&1; then echo "FAIL $name: ymm $flags failed"; ok=0; break; fi
			compiled="$(run "$name.$mode" | norm)"
			if [ "$compiled" != "$out" ]; then
				echo "FAIL $name: .$mode output differs from the source run"
				diff <(printf '%s\n' "$compiled") <(printf '%s\n' "$out") | head -10
				ok=0; break
			fi
		done
		if [ $ok = 1 ] && head -20 "$f" | grep -q '^#mode *= *strict'; then
			grep -q '^\.mode strict' "$name.yb" || { echo "FAIL $name: .yb does not remember the strict mode"; ok=0; }
			{ v="$(head -c 8 "$name.ymc" | od -An -tu4 | awk '{print $2}')"; [ "$v" = 2 ] || [ "$v" = 4 ] || [ "$v" = 6 ]; } || { echo "FAIL $name: .ymc header has no flags version"; ok=0; }
		elif [ $ok = 1 ]; then
			grep -q '^\.mode' "$name.yb" && { echo "FAIL $name: a non-strict .yb has a .mode line"; ok=0; }
		fi
		if [ $ok = 1 ]; then echo PASS; else echo FAIL; fi
		;;
	bad_*)
		ok=1
		if head -1 "$f" | grep -q '~ vm-only'; then
			for flags in "-c" "--emit-cpp"; do
				"$ymm" $flags "$f" >/dev/null 2>&1 || { echo "FAIL $name: ymm $flags should accept it (the error is found when the import runs)"; ok=0; }
			done
		else
			for flags in "-c" "-c -h" "--emit-cpp" "-t"; do
				other="$(run $flags "$f" | norm)"
				if [ "$other" != "$out" ]; then
					echo "FAIL $name: ymm $flags prints other diagnostics than ymm $f"
					diff <(printf '%s\n' "$out") <(printf '%s\n' "$other") | head -10
					ok=0; break
				fi
			done
			if [ -e "$name.ymc" ] || [ -e "$name.yb" ] || [ -e "$name.cpp" ] || [ -e "$name" ]; then echo "FAIL $name: a refused file left output behind"; ok=0; fi
		fi
		if [ $ok = 1 ]; then echo PASS; else echo FAIL; fi
		;;
	esac
}
export -f one run norm same
export ymm update here work to esc cr
jobs="${YMM_TEST_JOBS:-$(nproc 2>/dev/null || sysctl -n hw.ncpu 2>/dev/null || echo 4)}"
mkdir -p "$work/res"
cd "$work/src"
ls ok_*.ymm bad_*.ymm | xargs -P "$jobs" -I{} ${YMM_SLOT:-} bash -c 'one "$1" > "$work/res/$1.txt" 2>&1; n="${1%.ymm}"; find "$work/t/$n" -mindepth 1 ! -name "$n.*" -delete 2>/dev/null; true' _ {} # drop the copies of the other tests at once: ~190,000 files per run used up the inodes of /tmp when several checkouts tested together
for f in ok_*.ymm bad_*.ymm; do # report in name order, as the sequential loop did
	sed '$d' "$work/res/$f.txt"
	if [ "$(tail -1 "$work/res/$f.txt")" = PASS ]; then pass=$((pass + 1)); else fail=$((fail + 1)); fi
done
for t in types_*.ymm; do
	n="${t%.ymm}"
	if [ $update = 1 ]; then "$ymm" --dump-types "$t" > "$here/$n.types" 2>&1; continue; fi
	if [ "$("$ymm" --dump-types "$t" 2>&1)" != "$(cat "$here/$n.types")" ]; then
		echo "FAIL $n: type dump differs from $n.types"
		diff <("$ymm" --dump-types "$t" 2>&1) "$here/$n.types" | head -10
		fail=$((fail + 1))
	else pass=$((pass + 1)); fi
done
[ $update = 1 ] && { echo "updated the expected output of tests/strict"; exit 0; }

# real programs in strict form
mkdir -p "$work/ported"
cp "$here"/ported/*.ymm "$here"/ported/*.expected "$work/ported/"
for f in "$work"/ported/*.ymm; do
	n="$(basename "$f" .ymm)"
	cd "$work/ported"
	got="$($to "$ymm" "$n.ymm" </dev/null 2>&1 | grep -v '^Program finished' | norm)"
	if ! same "$got" "$(norm < "$n.expected")"; then
		echo "FAIL ported/$n: output differs from $n.expected"
		diff <(printf '%s\n' "$got") <(norm < "$n.expected") | head -10
		fail=$((fail + 1)); continue
	fi
	sed -E 's/^#mode *=.*$//' "$n.ymm" > "plain_$n.ymm"
	plain="$($to "$ymm" "plain_$n.ymm" </dev/null 2>&1 | grep -v '^Program finished' | norm)"
	if [ "$plain" != "$got" ]; then echo "FAIL ported/$n: output differs without the pragma line"; fail=$((fail + 1)); continue; fi
	"$ymm" -c "$n.ymm" >/dev/null 2>&1 && compiled="$($to "$ymm" "$n.ymc" </dev/null 2>&1 | grep -v '^Program finished' | norm)"
	if [ "${compiled:-}" != "$got" ]; then echo "FAIL ported/$n: the .ymc output differs"; fail=$((fail + 1)); continue; fi
	pass=$((pass + 1))
done
cd "$work/src"

# the checker's types against the VM's typeof, on every accepted program
if command -v python3 >/dev/null; then
	if python3 "$here/../../scripts/strict_soundness.py" --ymm "$ymm" "$here"/ok_*.ymm "$here"/ported/*.ymm 2>&1 | tail -3 | grep -q ' 0 unsound'; then pass=$((pass + 1)); else bad "soundness spot-check (scripts/strict_soundness.py)"; fi
fi


# ymm explain: every code
for code in S0001 S0002 S0003 S0004 S0005 S0006 S0007 S0008 S0009 S0010 S0011 S0012 S0013 S0014 S0015 S0016 S0017 S0018 S0019 S0020 S0021 S0022 S0023 S0024 S0025 S0026 S0027 S0028 S0029 S0030 S0031 S0032 S0033 S0034; do
	if ! $to "$ymm" explain $code </dev/null 2>&1 | grep -q "^$code: " || [ "$($to "$ymm" explain $code | wc -l)" -lt 6 ]; then bad "explain $code"; else pass=$((pass + 1)); fi
done
$to "$ymm" explain untyped-declaration 2>&1 | grep -q '^S0001: untyped-declaration' && pass=$((pass + 1)) || bad "explain by name"

# ymm fix: `let x = v` becomes `let x := v`; the result is accepted and runs the same
printf '#mode=strict\nlet g = 1\ndefine function main() -> None: {\n   let a = 5\n   let b, c = 1, 2\n   println(a, b, c, g)\n}\n' > fixme.ymm
$to "$ymm" fix --dry-run fixme.ymm >/dev/null 2>&1
cp fixme.ymm fixme_dry.ymm
$to "$ymm" fix fixme.ymm >/dev/null 2>&1
if grep -q 'let const a := 5' fixme.ymm && grep -q 'let const g := 1' fixme.ymm && grep -q 'let b, c := 1, 2' fixme.ymm && grep -q 'let a = 5' fixme_dry.ymm &&
	[ "$($to "$ymm" fixme.ymm 2>&1 </dev/null | head -1)" = "5 1 2 1" ]; then pass=$((pass + 1)); else bad "fix: unexpected result:"; cat fixme.ymm; fi

# the REPL refuses the pragma
repl="$(printf '#mode=strict\nexit\n' | $to "$ymm" 2>&1)"
echo "$repl" | grep -q "must come before any code" && pass=$((pass + 1)) || bad "repl accepts #mode"

# a corrupt strict header is refused cleanly; an old (version 1) .ymc is still read
"$ymm" -c ok_basic.ymm >/dev/null 2>&1
printf '\143' | dd of=ok_basic.ymc bs=1 seek=4 conv=notrunc 2>/dev/null
"$ymm" ok_basic.ymc 2>&1 </dev/null | grep -q "version 99" && pass=$((pass + 1)) || bad "wrong version in a strict .ymc"
printf '~ plain\ndefine function main(): { println("v1") }\n' > plain.ymm
"$ymm" -c plain.ymm >/dev/null 2>&1
[ "$(head -c 8 plain.ymc | od -An -tu4 | awk '{print $2}')" = 1 ] && [ "$($to "$ymm" plain.ymc 2>&1 </dev/null | head -1)" = "v1" ] && pass=$((pass + 1)) || bad "non-strict .ymc is not version 1"

# dead code after `return` in a `-> int` function: the unreachable-code warning, not S0025 (S15, checker finding F5)
printf '#mode=strict\ndefine function f() -> int: {\n   return 7\n   println("after")\n}\ndefine function main() -> None: { println(f()) }\n' > dead.ymm
[ "$($to "$ymm" dead.ymm 2>/dev/null </dev/null | head -1)" = "7" ] && pass=$((pass + 1)) || bad "dead code after return is refused"

# share/*.ymm (strict_share_scan.cpp): the strict backend refuses all of them. ok_*: `-t` builds with the old backend, output equal to the VM;
# bad_*: a list that something else still holds goes into a field, which the old backend copies: `-t` must refuse
for f in "$here"/share/*.ymm; do
	n="$(basename "${f%.ymm}")"; d="$(mktemp -d)"; cp "$f" "$d/"
	out="$(cd "$d" && ${to:+timeout 600} "$ymm" -t -o "$n.bin" "$n.ymm" 2>&1 </dev/null)" # a native build: minutes on a loaded machine
	case "$n" in
	ok_*) got="$("$d/$n.bin" 2>&1 </dev/null | tr -d '\r')"; [ "$got" = "$(tr -d '\r' < "${f%.ymm}.expected")" ] ;;
	*) echo "$out" | grep -q '^error\[unsupported\].*assigned to a field' && [ ! -e "$d/$n.bin" ] ;;
	esac && pass=$((pass + 1)) || bad "share/$n: $(echo "$out" | head -2 | cut -c1-200)"
	rm -rf "$d"
done

# refused/*.ymm: programs whose native build would not equal the VM (docs/strict-mode-log-s15.md): the native backend must refuse them, with the reason in <name>.reason
for f in "$here"/refused/*.ymm; do
	[ -e "$f" ] || continue
	want="$(head -1 "${f%.ymm}.reason")"
	got="$("$ymm" --emit-cpp --strict-report "$f" -o /dev/null 2>&1 </dev/null | grep '^strict-native' | sed -E 's/ at [0-9]+:[0-9]+( \(file .*\))?$//')"
	[ "$got" = "$want" ] && pass=$((pass + 1)) || bad "refused/$(basename "$f"): the native backend says '$got', expected '$want'"
done

# N1 (D196): where the old backend would print other output than the VM, `ymm -t` must stop with an error (nothing is built)
nt="$(mktemp -d)"
for n in list_field_shared_objs list_field_shared_ternary union_field_shared r2_vector_alias dict_field_handed_out n5_dict_field_list_dict n5_nested_copy_shares_inner n5_set_field_tuple n9_alias_ternary str_share_var_field_list str_share_loop_field str_share_param_field const_field_ref_arg const_field_ref_let const_field_ref_loop const_field_dict_write const_inner_field_held const_field_result_write; do
	cp "$here/refused/$n.ymm" "$nt/"
	if "$ymm" -t -o "$nt/$n.bin" "$nt/$n.ymm" >/dev/null 2>&1 </dev/null || [ -e "$nt/$n.bin" ]; then bad "refused/$n: ymm -t built a program the old backend would run wrongly"; else pass=$((pass + 1)); fi
	# N5 (D202): the error names the construct and says how to run the program
	em="$("$ymm" -t -o "$nt/$n.bin" "$nt/$n.ymm" 2>&1 </dev/null | grep -A1 '^error\[unsupported\]')"
	case "$em" in *"run it with \`ymm "*"$n.ymm"*) pass=$((pass + 1)) ;; *) bad "refused/$n: the -t error does not say that ymm $n.ymm runs the program: $em" ;; esac
done
rm -rf "$nt"

# D208: the circle check (W0050) shows in a native build of a strict file, is an error with --release, and a VM run says nothing
# D214: a program whose tasks share plain state runs on one worker and says so (one_*); the others keep all workers (all_*)
for f in "$here"/one_worker/*.ymm; do
	case "$(uname -s)" in MINGW* | MSYS* | CYGWIN*) break ;; esac # no native tasks in that build
	n="$(basename "${f%.ymm}")"
	got="$(cd "$here/one_worker" && "$ymm" --emit-cpp "$n.ymm" -o /dev/null 2>&1 </dev/null | grep -cE '^note: the tasks of this program run on one worker|^error')"
	case "$n" in one_*) want=1 ;; *) want=0 ;; esac
	[ "$got" = "$want" ] && pass=$((pass + 1)) || bad "one_worker/$n: the one-worker note is $([ "$want" = 1 ] && echo missing || echo there)"
done
# D216: only the strict native backend has weak fields: a native build of a non-strict file refuses them (it used to ignore the word)
got="$(printf 'define class N: {\n   #public:\n      define function __construct__(): { let weak self.up: N | None = None }\n   #private:\n   #protected:\n}\ndefine function main(): { println(N().up) }\n' > "$work/weak_dyn.ymm" && "$ymm" --emit-cpp "$work/weak_dyn.ymm" -o /dev/null 2>&1 </dev/null | grep -c 'cannot transpile a `weak` field')"
[ "$got" = 1 ] && pass=$((pass + 1)) || bad "weak_dyn: a weak field in a non-strict file is not refused by the native build"
# the binding hooks are refused once, not at every mention (the definition and each use gave one error each)
got="$(printf 'define class H: {\n   #public:\n      define function __construct__(v): { let self.v = v }\n      define function __copy__(): { return H(self.v) }\n      define function __ref__(): { return self }\n   #private:\n   #protected:\n}\ndefine function main(): { println(H(1).__copy__().v) }\n' > "$work/hook_dyn.ymm" && "$ymm" --emit-cpp "$work/hook_dyn.ymm" -o /dev/null 2>&1 </dev/null | grep -c '^error\[unsupported\]')"
[ "$got" = 1 ] && pass=$((pass + 1)) || bad "hook_dyn: the binding hooks of a non-strict file are refused $got times, not once"
for f in "$here"/cycle_warn/*.ymm; do
	n="$(basename "${f%.ymm}")"
	got="$(cd "$here/cycle_warn" && "$ymm" --emit-cpp "$n.ymm" -o /dev/null 2>&1 </dev/null; echo "rc=$?")"
	got="$(printf '%s\n' "$got" | tr -d '\r' | sed 's/\.ymm/.Y/g')" # (Windows ends the lines of a warning with CR LF)
	[ "$got" = "$(tr -d '\r' < "${f%.ymm}.expected")" ] && pass=$((pass + 1)) || { bad "cycle_warn/$n: --emit-cpp output differs from $n.expected"; diff <(printf '%s\n' "$got") <(tr -d '\r' < "${f%.ymm}.expected") | head -6; }
	rel="$(cd "$here/cycle_warn" && "$ymm" --emit-cpp --release "$n.ymm" -o /dev/null >/dev/null 2>&1 </dev/null; echo "rc=$?")"
	[ "$rel" = "$(tr -d '\r' < "${f%.ymm}.release")" ] && pass=$((pass + 1)) || bad "cycle_warn/$n: --release exit status is not $(cat "${f%.ymm}.release")"
	vm="$(cd "$here/cycle_warn" && "$ymm" --quiet "$n.ymm" 2>&1 </dev/null | grep -c W0050)"
	[ "$vm" = 0 ] && pass=$((pass + 1)) || bad "cycle_warn/$n: a VM run shows W0050"
done

# the native backend tests (tests/strict/native/run.sh): each program takes the native backend and prints what the VM prints
if [ "${STRICT_NATIVE:-1}" != 0 ] && command -v python3 >/dev/null && command -v c++ >/dev/null; then
	nat="$(bash "$here/native/run.sh" "$ymm" 2>&1)" && pass=$((pass + 1)) || { bad "native backend tests (tests/strict/native/run.sh)"; printf '%s\n' "$nat" | tail -20; }
fi


# libraries in strict mode (tests/strict/libs/run.sh): a kit-based test library, the checker with its signatures, the VM and the native backend
if [ "${STRICT_NATIVE:-1}" != 0 ] && command -v c++ >/dev/null; then
	lib="$(bash "$here/libs/run.sh" "$ymm" 2>&1)" && pass=$((pass + 1)) || { bad "strict library tests (tests/strict/libs/run.sh)"; printf '%s\n' "$lib" | tail -20; }
fi

# the names a native program's functions may not take (src/transpiler/strict_emit_reserved.inc) come from the runtime headers: stale after a header change
python3 "$here/../../scripts/gen_emit_reserved.py" --check && pass=$((pass + 1)) || bad "src/transpiler/strict_emit_reserved.inc is out of date: run scripts/gen_emit_reserved.py"

# the C++ text for a reader: names, shape and layout (after a wanted change: ymm --emit-cpp tests/strict/emit/readable.ymm -o tests/strict/emit/readable.cpp)
"$ymm" --emit-cpp "$here/emit/readable.ymm" -o "$work/readable.cpp" > /dev/null 2>&1
emitdiff="$(diff <(tr -d '\r' < "$here/emit/readable.cpp") <(tr -d '\r' < "$work/readable.cpp") | head -8)"
[ -z "$emitdiff" ] && [ -s "$work/readable.cpp" ] && pass=$((pass + 1)) || bad "emit/readable: the emitted C++ differs from readable.cpp: $emitdiff"

echo "$pass passed, $fail failed"
[ $fail = 0 ]
