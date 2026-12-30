#!/usr/bin/env bash
# Stress runner of the multi-worker native runtime (docs/concurrency-workers.md).
#   tests/native_rt/stress.sh [plain|tsan|asan] [ROUNDS] [path/to/ymm] [NAME...]
# Every strict program of strict_examples/book/ch17, tests/concurrency/native and tests/native_rt/bench (reduced sizes; NAME also from tests/strict/native) is built with `ymm --emit-cpp` and compiled in the
# given mode (tsan / asan: the program, src/strict_rt.cpp, src/task_rt.cpp and src/strict_task_rt.cpp are all instrumented, the rest of the core comes from libylang_core.so),
# run once with ONE worker (reference) and ROUNDS times with 2, 3, 4, 8 and the hardware thread count of workers. A run must exit like the reference, must not hang (timeout 120),
# must not crash or report a sanitizer error, and its output lines (sorted) must be the reference's. Programs whose output depends on the scheduling (priorities, deadlock
# detection order: which task closes a deadlock cycle) are only checked for crash and hang.
# Scratch goes to $NRT_STRESS_OUT (default /tmp/nrt_stress). Exit status 0 when everything held.
set -u
here="$(cd "$(dirname "$0")" && pwd)"
root="$here/../.."
mode=plain
case "${1:-}" in plain|tsan|asan) mode=$1; shift;; esac
rounds=${1:-5}; shift || true
ymm="${1:-$root/build/release/ymm}"; shift || true
ymm="$(cd "$(dirname "$ymm")" && pwd)/$(basename "$ymm")"
lib="$(dirname "$ymm")"
# one folder per checkout: a shared one let two worktrees overwrite (and run) each other's binaries
out="${NRT_STRESS_OUT:-/tmp/nrt_stress_$(cd "$root" && pwd -P | cksum | cut -d' ' -f1)}/$mode"
mkdir -p "$out"
root="$(cd "$root" && pwd)"
inc="-I$root/include/ylang -I$root/include -I$root/src"
case $mode in
	tsan|asan) export YS_TASK_FLAGS="${YS_TASK_FLAGS:-} task-stack=262144";; # instrumented frames are several times bigger: a 64 KB task stack would overflow in the unwinder before the software limit
esac
case $mode in
	tsan) flags="-std=c++17 -O1 -g -w -fPIE -fsanitize=thread -DYS_CTX_UCONTEXT -DYLANG_NO_HEAVY_INCLUDES"; export TSAN_OPTIONS="halt_on_error=1 second_deadlock_stack=1";;
	asan) flags="-std=c++17 -O1 -g -w -fPIE -fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer -DYLANG_NO_HEAVY_INCLUDES"; export ASAN_OPTIONS=detect_leaks=0 UBSAN_OPTIONS=halt_on_error=1;;
	*) flags="-std=c++17 -O2 -w -fPIE -DYLANG_NO_HEAVY_INCLUDES";;
esac
san=""; [ $mode = tsan ] && san="-fsanitize=thread"; [ $mode = asan ] && san="-fsanitize=address,undefined"
ctxo=""
if [ $mode = plain ] || [ $mode = asan ]; then c++ $flags -c "$root/src/ctx_switch_x86_64.S" -o "$out/ctx.o" && ctxo="$out/ctx.o"; fi
if [ $mode != plain ]; then # the runtime files instrumented too
	rtflags="$flags -DREPLXX_STATIC -DYLANG_HAS_XTEST -DYLANG_HAVE_FFI -I${NRT_REPLXX_INC:-/tmp/b_cw/_deps/replxx-src/include}"
	for f in strict_rt task_rt strict_task_rt; do
		[ -f "$out/$f.o" ] || c++ $rtflags $inc -c "$root/src/$f.cpp" -o "$out/$f.o" || { echo "building $f failed"; exit 1; }
	done
	rto="$out/strict_rt.o $out/task_rt.o $out/strict_task_rt.o"
else
	rto=""
fi
# programs whose output order is the scheduler's business
sched_dep=" priority_inherit_join priority_order priority_inherit rwlock_writer_pref deadlock_lock deadlock_quiet "
small() { sed -e 's/30000000/300000/g; s/200000/4000/g; s/range(0, 20000)/range(0, 500)/; s/range(0, 100000)/range(0, 3000)/' "$1"; }
names="$*"
if [ -z "$names" ]; then
	names="$(ls "$root/strict_examples/book/ch17" "$root/tests/concurrency/native" "$here/bench" | grep '\.ymm$' | sed 's/\.ymm$//' | sort -u)"
fi
# memory-curve programs (n10_memory: RSS growth over thousands of tasks) mean nothing under a sanitizer (its shadow memory grows with every task): plain mode only
[ $mode = plain ] || names="$(printf '%s\n' $names | grep -v '_memory$' | tr '\n' ' ')"
nw=$(nproc)
bad=0 ok=0 skipped=0
for n in $names; do
	src=""; for d in "$root/strict_examples/book/ch17" "$root/tests/concurrency/native" "$here/bench" "$root/tests/strict/native"; do [ -f "$d/$n.ymm" ] && src="$d/$n.ymm" && break; done
	[ -n "$src" ] || continue
	case "$src" in */bench/*) small "$src" > "$out/$n.ymm";; *) cp "$src" "$out/$n.ymm";; esac
	fl="$(sed -n 's/^~ flags: *//p' "$out/$n.ymm" | head -1)"
	case "$fl" in *deterministic*) skipped=$((skipped + 1)); continue;; esac # deterministic runs use one worker by definition
	(cd "$out" && "$ymm" --emit-cpp $fl "$n.ymm" -o "$n.cpp" >/dev/null 2>&1) || { skipped=$((skipped + 1)); continue; }
	if ! (cd "$out" && c++ $flags $inc -c "$n.cpp" -o "$n.o" 2>"$n.cerr" && c++ $san "$n.o" $rto $ctxo -no-pie -rdynamic -Wl,-rpath,"$lib" "$lib/libylang_core.so" -lm -ldl -lrt -pthread -o "p_$n" 2>>"$n.cerr"); then
		echo "BUILD FAILED $n: $(tail -1 "$out/$n.cerr" | cut -c1-120)"; bad=$((bad + 1)); continue
	fi
	ref="$(cd "$out" && YMM_WORKERS=1 timeout 120 "./p_$n" </dev/null 2>&1; echo "rc=$?")"
	refrc="$(printf '%s\n' "$ref" | tail -1)"
	refsorted="$(printf '%s\n' "$ref" | sed '/doesn.t fully support makecontext/d; s/Program finished successfully in .*//; s/in [0-9.e+-]* seconds//' | sort)"
	fails=0
	for r in $(seq 1 "$rounds"); do
		for w in 2 3 4 8 $nw; do
			# every other run forces the lazy pool to start at once (steal age 0, no minimum service time): the small programs would end before the pool ever started (Concurrency 1.4.1)
			if [ $(( (r + w) % 2 )) = 0 ]; then early="YS_STEAL_US=0 YS_STEAL_MIN_US=0"; else early="X=1"; fi
			res="$(cd "$out" && env $early YMM_WORKERS=$w timeout 120 "./p_$n" </dev/null 2>&1; echo "rc=$?")"
			rc="$(printf '%s\n' "$res" | tail -1)"
			if printf '%s\n' "$res" | grep -q "ThreadSanitizer\|AddressSanitizer\|runtime error:"; then echo "SANITIZER $n (workers $w)"; printf '%s\n' "$res" | grep -m3 "WARNING\|ERROR\|runtime error"; fails=1; break 2; fi
			[ "$rc" = "rc=124" ] && { echo "HANG $n (workers $w)"; fails=1; break 2; }
			case "$rc" in rc=13[0-9]|rc=134|rc=139) echo "CRASH $n ($rc, workers $w)"; fails=1; break 2;; esac
			case "$sched_dep" in *" $n "*) continue;; esac
			[ "$rc" = "$refrc" ] || { echo "EXIT $n: $rc, one worker gave $refrc (workers $w)"; fails=1; break 2; }
			got="$(printf '%s\n' "$res" | sed '/doesn.t fully support makecontext/d; s/Program finished successfully in .*//; s/in [0-9.e+-]* seconds//' | sort)"
			[ "$got" = "$refsorted" ] || { echo "OUTPUT $n differs from the one-worker run (workers $w)"; fails=1; break 2; }
		done
	done
	if [ $fails = 0 ]; then ok=$((ok + 1)); else bad=$((bad + 1)); fi
done
echo "stress ($mode, $rounds rounds x 5 worker counts): $ok programs clean, $bad failed, $skipped skipped (refused natively or deterministic)"
[ $bad = 0 ]
