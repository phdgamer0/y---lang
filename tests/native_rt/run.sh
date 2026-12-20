#!/usr/bin/env bash
# Build and run the native task runtime tests (Linux x86-64).
#   tests/native_rt/run.sh            plain build, flags of native programs (-std=c++17 -O3 -fPIE)
#   tests/native_rt/run.sh asan       ASan + UBSan build
#   tests/native_rt/run.sh NAME...    only these tests (after the optional mode word)
set -u
cd "$(dirname "$0")/../.."
mode=plain
if [ "${1:-}" = asan ] || [ "${1:-}" = plain ]; then mode=$1; shift; fi
out=${NRT_OUT:-/tmp/nrt_tests}
mkdir -p "$out"
cxx=${CXX:-c++}
exe=$out/test_$mode
if [ "$(uname -s)-$(uname -m)" != Linux-x86_64 ]; then echo "native tasks not available on this platform yet: skipped"; exit 0; fi
if [ "$mode" = asan ]; then
	flags="-std=c++17 -O1 -g -w -fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer"
	export ASAN_OPTIONS=detect_leaks=1:abort_on_error=0 UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1
else
	flags="-std=c++17 -O3 -w -fPIE -ffp-contract=off"
fi
$cxx $flags -Iinclude/ylang -c src/task_rt.cpp -o "$out/task_rt_$mode.o" &&
	$cxx $flags -c src/ctx_switch_x86_64.S -o "$out/ctx_$mode.o" &&
	$cxx $flags -Iinclude/ylang tests/native_rt/test_native_rt.cpp "$out/task_rt_$mode.o" "$out/ctx_$mode.o" -o "$exe" || { echo "build failed"; exit 1; }
tests=("$@")
[ ${#tests[@]} -eq 0 ] && tests=($("$exe" list))
bad=0
for t in "${tests[@]}"; do
	if ! timeout 120 "$exe" "$t"; then echo "FAILED: $t"; bad=1; fi
done
[ $bad -eq 0 ] && echo "all native_rt tests passed ($mode)"
exit $bad
