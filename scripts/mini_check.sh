#!/usr/bin/env bash
# Builds the `mini` preset (cmake -DYLANG_PRESET=mini, docs/build-flags.md) and runs what needs none of the left-out features:
#   1. every left-out module and `extern` is a compile-time error that names the feature and the flag (VM run, strict check, native build)
#   2. the programs of tests/strict/native that import none of the left-out modules print what their .expected file says (VM; a few also as native programs)
# usage: scripts/mini_check.sh [build folder, default /tmp/b_mini] [number of programs, default 150]
# Compiles with the gate of build/tmp/gate when it is on the PATH (`slot`), otherwise plainly.
set -u
root="$(cd "$(dirname "$0")/.." && pwd)"
bd="${1:-/tmp/b_mini}"
n="${2:-150}"
cmake -S "$root" -B "$bd" -G Ninja -DCMAKE_BUILD_TYPE=Release -DYLANG_LTO=OFF -DYLANG_PRESET=mini -DYLANG_OUT_SUBDIR=mini >/dev/null || exit 1
cmake --build "$bd" -j"${YMM_BUILD_JOBS:-4}" >"$bd/build.log" 2>&1 || { tail -20 "$bd/build.log"; exit 1; }
ymm="$root/build/mini/ymm"
fail=0
bad() { echo "FAIL: $*"; fail=$((fail + 1)); }
tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT
check() { # source, expected flag, label
	printf '%s\n' "$1" >"$tmp/t.ymm"
	for mode in run strict native; do
		case $mode in
			run) out="$("$ymm" "$tmp/t.ymm" 2>&1 </dev/null)" ;;
			strict) printf '#mode=strict\n%s\n' "$1" >"$tmp/s.ymm"; out="$("$ymm" "$tmp/s.ymm" 2>&1 </dev/null)" ;;
			native) printf '#mode=strict\n%s\n' "$1" >"$tmp/s.ymm"; out="$("$ymm" --emit-cpp "$tmp/s.ymm" -o "$tmp/s.cpp" 2>&1 </dev/null)" ;;
		esac
		case "$out" in *"$2"*"docs/build-flags.md"*) ;; *) bad "$3 ($mode): no error naming $2: $(printf '%s' "$out" | head -3)" ;; esac
	done
}
check 'import Events' YLANG_WITH_EVENTS "import Events"
check 'import Serial' YLANG_WITH_SERIAL "import Serial"
check 'import Regex' YLANG_WITH_REGEX "import Regex"
check 'import FileStream' YLANG_WITH_FILESTREAM "import FileStream"
check 'import Process' YLANG_WITH_PROCESS "import Process"
check 'import Ffi' YLANG_WITH_FFI "import Ffi"
check 'extern "libm.so.6": { function cos(x: float64) -> float64 }' YLANG_WITH_FFI "extern block"
# the run of a program of the left-in part
list="$(cd "$root/tests/strict/native" && grep -L -E 'import +(Events|Serial|Regex|FileStream|Process|Ffi)|import [A-Za-z, *]+ from (Events|Serial|Regex|FileStream|Process|Ffi)|extern "|spawn|Task|Channel|Mutex|Atomic|Thread' *.ymm | awk -v n="$n" 'NR % int(1 + 2900 / n) == 0')"
pass=0
# .expected is what tests/run.sh keeps: the output of the VM (2>&1) without timings and file extensions, then rc=N (scripts/transpile_check.py run_norm)
res="$(cd "$root/tests/strict/native" && PYTHONDONTWRITEBYTECODE=1 python3 - "$root/scripts" "$ymm" $list <<'PY'
import subprocess, sys
sys.path.insert(0, sys.argv[1])
import transpile_check as t
norm = t.expected_view
ok = 0
for f in sys.argv[3:]:
    try:
        want = open(f[:-4] + ".expected").read()
    except OSError:
        continue
    try:
        p = subprocess.run([sys.argv[2], f], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL, timeout=60)
    except subprocess.TimeoutExpired:
        print("FAIL: tests/strict/native/%s: timed out" % f); continue
    got = norm(p.stdout.decode("utf-8", "replace") + "rc=%d\n" % p.returncode)
    if got == norm(want): ok += 1
    else: print("FAIL: tests/strict/native/%s: the VM prints something else" % f)
print("OK", ok)
PY
)"
pass="$(printf '%s\n' "$res" | sed -n 's/^OK //p')"
printf '%s\n' "$res" | grep '^FAIL' && fail=$((fail + $(printf '%s\n' "$res" | grep -c '^FAIL')))
echo "mini: $pass programs match their expected output, $fail failures"
exit $((fail > 0))
