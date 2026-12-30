#!/usr/bin/env bash
# Native backend for `#mode=strict` (docs/strict-mode-log-s3.md): every program of this folder must
#   1. take the native backend (`ymm --emit-cpp --strict-report` says "strict-native: yes"): a program that silently falls back to
#      the old backend proves nothing about the new one, and
#   2. print, built natively, what the VM printed (<name>.expected: output 2>&1 and rc=N, as tests/run.sh keeps it; an uncaught
#      error compares by its header line and exit status), through scripts/transpile_check.py.
# The applications of apps/native.txt must take the native backend too (1; apps/run.sh compares their output).
#
# usage: tests/strict/native/run.sh [path/to/ymm] [--update]   (--update rewrites the .expected files from the VM)
set -u
export YMM_NO_FALLBACK=1 # strict C++ that does not compile is a failure here, not a build with the older backend
here="$(cd "$(dirname "$0")" && pwd)"
ymm="${1:-$here/../../../build/release/ymm}"
[ -x "$ymm" ] || { echo "ymm binary not found: $ymm"; exit 1; }
ymm="$(cd "$(dirname "$ymm")" && pwd)/$(basename "$ymm")"
flag="--expected --strict"
[ "${2:-}" = "--update" ] && flag="--write-expected"
fail=0
log="$(mktemp)"
cd "$here"
# Windows: programs the native backend cannot take there. All but native_methods_all_types use tasks: native tasks need Linux x86-64 / macOS (the backend reports VM-only);
# native_methods_all_types: the cl.exe build has no __int128, so no range proofs (strict_range.hpp) and `fill(k * 2)` may overflow
winskip=""
case "$(uname -s)" in MINGW*|MSYS*|CYGWIN*) winskip=" channel_crew task_map_nested_split message_tuples exit_from_main_workers spawn_copies_once channel_tuple_with_list task_map_parallel nest_task advance_lazy_self spawn_const_rows error_declared_defaults task_map_named task_map_named_global pure_modules_many_tasks thread_os_ffi_overlap native_methods_all_types n10_each_objs json_deep_tasks task_globals task_spawn_args task_spawn_class task_map_const_strs json_many_tasks union_copies_spawn spawn_tick_call_effects short_loops_tasks value_task sp11_task_recursion sp12_borrow_obj_param sp13_borrow_loop_elem const_task_capture " ;; esac
for f in *.ymm; do
	case "$winskip" in *" ${f%.ymm} "*) continue ;; esac
	rep="$("$ymm" --emit-cpp --strict-report "$f" -o /dev/null 2>&1 </dev/null | grep '^strict-native')"
	if [ "$rep" != "strict-native: yes" ]; then echo "FAIL native/${f%.ymm}: not on the native backend ($rep)"; fail=$((fail + 1)); fi
done
while read -r app needs lib; do # the applications that must stay on the native backend (apps/native.txt)
	case "$app" in ''|'#'*) continue ;; esac
	if [ "$lib" = tasks ] && [ -n "$winskip" ]; then echo "SKIP apps/$app: native tasks"; continue; fi
	rep="$(cd "$here/../../../apps/$app" && "$ymm" --emit-cpp --strict-report src/main.ymm -o /dev/null 2>&1 </dev/null)"
	if [ "$needs" = needs ] && ! grep -q '^strict-native' <<< "$rep" && grep -qi "$lib" <<< "$rep"; then echo "SKIP apps/$app: $lib is not installed"; continue; fi
	if ! grep -q '^strict-native: yes' <<< "$rep"; then echo "FAIL apps/$app: not on the native backend ($(grep -m1 -E '^strict-native|error' <<< "$rep"))"; fail=$((fail + 1)); fi
done < <(tr -d '\r' < "$here/../../../apps/native.txt") # (a Windows checkout has CRLF)
[ $fail = 0 ] || exit 1
case "$(uname -s)" in MINGW*|MSYS*|CYGWIN*) echo "SKIP native builds on Windows: scripts/transpile_check.py builds with g++ (gch, nm), not cl.exe; the strict-native report above ran, the msvc-native CI job compiles emitted C++ with cl"; rm -f "$log"; exit 0 ;; esac
python3 "$here/../../../scripts/transpile_check.py" --ymm "$ymm" $flag --json "$log.json" "$here" > "$log" 2>&1
status=$?
if grep -q "No space left on device" "$log"; then # not a test failure: the scratch disk (the temp dir, a RAM disk here) filled up while the programs ran
	echo "INFRASTRUCTURE ERROR: scratch disk full: ${YMM_CHECK_RUN:-${TMPDIR:-/tmp}} (free space, or set YMM_CHECK_RUN / YMM_CHECK_TMP / TMPDIR to a bigger disk, and run again)"
	df -h "${YMM_CHECK_RUN:-${TMPDIR:-/tmp}}" 2>/dev/null | tail -1
	rm -f "$log"; exit 2
fi
grep -E "^NOT PASSING" "$log" | head -20
[ $status = 0 ] && echo "native backend tests: all programs pass" || tail -15 "$log"
if [ $status != 0 ] && [ -f "$log.json" ]; then # name the programs and the first differing line (a CI log has nothing else to go on)
	python3 -c 'import json,sys; [print("  %s: %s %s" % (r.get("path", "?"), r.get("reason", ""), r.get("detail", ""))) for r in json.load(open(sys.argv[1]))["programs"] if r.get("class") != "pass" and "no .expected" not in (str(r.get("reason", "")) + str(r.get("detail", ""))) and r.get("class") not in ("module", "vm_skip", "by_nature")]' "$log.json"
fi
rm -f "$log" "$log.json"
exit $status
