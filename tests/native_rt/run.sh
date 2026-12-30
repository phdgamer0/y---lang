#!/usr/bin/env bash
# Build and run the native task runtime tests (Linux x86-64).
#   tests/native_rt/run.sh            plain build, flags of native programs (-std=c++17 -O3 -fPIE)
#   tests/native_rt/run.sh asan       ASan + UBSan build
#   tests/native_rt/run.sh portable   the macOS backends on Linux: ucontext context switch + poll(2) waits (-DYS_CTX_UCONTEXT -DYS_IO_POLL), no assembly
#   tests/native_rt/run.sh tsan       ThreadSanitizer build (the runtime must be clean; one worker today, so it checks the switch and the poll thread-safety rules)
#   tests/native_rt/run.sh arm64      compile check only: the arm64 context switch assembled for aarch64 with clang (nothing is run)
#   tests/native_rt/run.sh NAME...    only these tests (after the optional mode word)
set -u
cd "$(dirname "$0")/../.."
mode=plain
if [ "${1:-}" = tsan ] || [ "${1:-}" = asan ] || [ "${1:-}" = plain ] || [ "${1:-}" = portable ] || [ "${1:-}" = arm64 ]; then mode=$1; shift; fi
# one folder per checkout: a shared one let two worktrees overwrite (and run) each other's binaries
out=${NRT_OUT:-/tmp/nrt_tests_$(pwd -P | cksum | cut -d" " -f1)}
mkdir -p "$out"
cxx=${CXX:-c++}
to="timeout 120"
ext=""
exe=$out/test_$mode
win=0
case "$(uname -s)" in MINGW* | MSYS*) win=1; to=""; ext=.exe; exe=$exe.exe ;; esac # Windows (MSYS2 MinGW g++): the fibers backend, plain mode only (untested until the Windows CI job is green)
if [ $win = 1 ]; then
	[ "$mode" = plain ] || { echo "only the plain mode runs on Windows: skipped"; exit 0; }
elif [ "$(uname -s)-$(uname -m)" != Linux-x86_64 ]; then echo "native tasks not available on this platform yet: skipped"; exit 0; fi
if [ "$mode" = arm64 ]; then # no arm64 machine needed: assemble the switch and check the runtime compiles for the target
	cl=${CLANG:-clang++}
	command -v "$cl" >/dev/null || { echo "arm64 compile check skipped: no clang"; exit 0; }
	# only the switch is assembled: a syntax check of task_rt.cpp needs an arm64 sysroot (the host x86 headers make clang cross-compile it as 32 bit)
	$cl --target=aarch64-linux-gnu -c src/ctx_switch_aarch64.S -o "$out/ctx_arm64.o" &&
		echo "arm64 compile check ok (src/ctx_switch_aarch64.S assembled, nothing run; the C++ runtime is built and run by the arm64 CI job)" && exit 0
	echo "arm64 compile check FAILED"; exit 1
fi
if [ "$mode" = asan ]; then
	flags="-std=c++17 -O1 -g -w -fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer"
	export ASAN_OPTIONS=detect_leaks=1:abort_on_error=0 UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1
elif [ "$mode" = tsan ]; then
	# stackful tasks switch stacks by hand: ThreadSanitizer only understands that through its fiber API, so the build uses the ucontext switch (swapcontext is intercepted)
	flags="-std=c++17 -O1 -g -w -fsanitize=thread -fno-omit-frame-pointer -DYS_CTX_UCONTEXT"
	export TSAN_OPTIONS=halt_on_error=1
elif [ "$mode" = portable ]; then
	flags="-std=c++17 -O2 -w -fPIE -DYS_CTX_UCONTEXT -DYS_IO_POLL"
elif [ $win = 1 ]; then
	flags="-std=c++17 -O2 -w -DYS_WIN_FIBERS"
else
	flags="-std=c++17 -O3 -w -fPIE -ffp-contract=off"
fi
libs=""
[ $win = 1 ] && libs="-lws2_32 -pthread"
ctxo=""
if [ "$mode" != portable ] && [ "$mode" != tsan ] && [ $win = 0 ]; then $cxx $flags -c src/ctx_switch_x86_64.S -o "$out/ctx_$mode.o" && ctxo="$out/ctx_$mode.o"; fi
$cxx $flags -Iinclude/ylang -c src/task_rt.cpp -o "$out/task_rt_$mode.o" &&
	$cxx $flags -Iinclude/ylang tests/native_rt/test_native_rt.cpp "$out/task_rt_$mode.o" $ctxo -o "$exe" $libs || { echo "build failed"; exit 1; }
explicit=$#
tests=("$@")
[ ${#tests[@]} -eq 0 ] && tests=($("$exe" list | tr -d "\r"))
if [ "$mode" = tsan ] || [ $win = 1 ]; then # the two stress tests map 100k+ tasks: TSan's shadow memory and bigger frames do not fit the 64 KB task stacks / address space
	keep=(); for t in "${tests[@]}"; do case "$t" in throughput|memory) echo "skip $t (tsan)";; *) keep+=("$t");; esac; done; tests=("${keep[@]}")
fi
bad=0
for t in "${tests[@]}"; do
	$to "$exe" "$t"; rc=$?; if [ $rc != 0 ]; then echo "FAILED: $t (exit $rc)"; bad=1; fi
done
# the strict task layer (Channel, Mutex, RwLock, Atomic, select, join, cancel) on several workers: src/strict_task_rt.cpp with a stub of the strict runtime
if [ $explicit -eq 0 ]; then
	sexe=$out/test_strict_$mode$ext
	$cxx $flags -Iinclude -Iinclude/ylang -c tests/native_rt/test_strict_tk.cpp -o "$out/stk_test_$mode.o" &&
		$cxx $flags -Iinclude -Iinclude/ylang -c src/strict_task_rt.cpp -o "$out/stk_rt_$mode.o" &&
		$cxx $flags -Iinclude -c src/slab.cpp -o "$out/slab_$mode.o" &&
		$cxx $flags "$out/slab_$mode.o" "$out/stk_test_$mode.o" "$out/stk_rt_$mode.o" "$out/task_rt_$mode.o" $ctxo -o "$sexe" $libs || { echo "strict test build failed"; exit 1; }
	for t in $("$sexe" list | tr -d "\r"); do
		$to "$sexe" "$t"; rc=$?; if [ $rc != 0 ]; then echo "FAILED: strict $t (exit $rc)"; bad=1; fi
	done
fi
# the small-block allocator behind native programs, with threads that free each other's blocks (a sanitizer build tests the lists, not the replaced `operator new`)
if [ $explicit -eq 0 ] && [ "$mode" != portable ] && [ $win = 0 ]; then
	short=""; force=""
	if [ "$mode" != plain ]; then short=short; force="-DYS_SLAB=1 -DYS_SYSTEM_NEW"; fi
	$cxx $flags $force -Iinclude tests/native_rt/test_slab.cpp src/slab.cpp -o "$out/test_slab_$mode" -pthread || { echo "allocator test build failed"; exit 1; }
	$to "$out/test_slab_$mode" $short || bad=1
fi
[ $bad -eq 0 ] && echo "all native_rt tests passed ($mode)"
exit $bad
