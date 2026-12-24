#!/usr/bin/env bash
# Native lane of the concurrency conformance suite (docs/concurrency.md, "Native tasks").
# Every strict program of strict_examples/book/ch17 (the strict ports of tests/concurrency) is run by the VM and as a native program (`ymm -t`): the
# output must be the same. A program the native backend refuses is reported as REFUSED with its reason (not a failure: the listed ones are the
# known gaps); `~ vm-only: why` in a header line of tests/concurrency/native_vm_only.txt (name: why) lists programs that cannot match on purpose.
# On platforms without native tasks (anything but Linux x86-64) every program must be refused with the VM-only message.
# usage: tests/concurrency/native.sh [path/to/ymm] [NAME...]
set -u
here="$(cd "$(dirname "$0")" && pwd)"
ymm="${1:-$here/../../build/release/ymm}"
[ -f "$ymm" ] || ymm="$ymm.exe"
[ -x "$ymm" ] || { echo "ymm binary not found: $ymm"; exit 1; }
ymm="$(cd "$(dirname "$ymm")" && pwd)/$(basename "$ymm")"
shift || true
src="$here/../../strict_examples/book/ch17"
src2="$here/native" # strict programs of the 1.1 API (RwLock, priorities, cancel_after, Task.each/map/fold, Thread.start): same lane
vmonly="$here/native_vm_only.txt"
to=""; command -v timeout >/dev/null && to="timeout 60"
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT
pass=0 fail=0 refused=0 vmo=0 parok=0 parbad=""
norm() { sed -E "/^Program finished successfully in /d; s/\r\$//; s/in [0-9.e+-]+ seconds/in X seconds/; s#$work/[^ ]*/##g"; }
names="$*"
[ -z "$names" ] && names="$(ls "$src" "$src2" | grep '\.ymm$' | sed 's/\.ymm$//')"
for name in $names; do
	f="$src/$name.ymm"
	[ -f "$f" ] || f="$src2/$name.ymm"
	[ -f "$f" ] || { echo "BAD $name: no such program"; fail=$((fail + 1)); continue; }
	why="$(sed -n "s/^$name: *//p" "$vmonly" 2>/dev/null | head -1)"
	if [ -n "$why" ]; then echo "VM-ONLY $name: $why" | cut -c1-120; vmo=$((vmo + 1)); continue; fi
	[ $name = n10_memory ] && { [ ! -r /proc/self/statm ] || case "$(uname -s)" in MINGW* | MSYS* | CYGWIN*) true ;; *) false ;; esac; } && { echo "SKIP $name: it reads its memory size from /proc"; continue; }
	flags="$(sed -n 's/^~ flags: *//p' "$f" | head -1)"
	mkdir -p "$work/$name" && cp "$f" "$work/$name/" && cd "$work/$name" || exit 1
	vm="$($to "$ymm" $flags "$name.ymm" </dev/null 2>&1; echo "rc=$?")"
	vm="$(printf '%s\n' "$vm" | norm)"
	b="$("$ymm" -t $flags -o "$work/$name/prog" "$name.ymm" 2>&1; echo "rc=$?")"
	if ! printf '%s' "$b" | grep -q 'Successfully built native executable'; then
		reason="$(printf '%s\n' "$b" | grep -E 'refuses it|VM-only|cannot transpile' | head -1 | cut -c1-150)"
		echo "REFUSED $name: ${reason:-$(printf '%s\n' "$b" | tail -2 | head -1 | cut -c1-150)}"
		refused=$((refused + 1)); cd "$here" || exit 1; continue
	fi
	# exact lane: ONE worker (the VM's own order of tasks); parallel lane: several workers, the multiset of output lines and the exit status must be the VM's
	nat="$(YMM_WORKERS=1 $to "$work/$name/prog" </dev/null 2>&1; echo "rc=$?")"
	nat="$(printf '%s\n' "$nat" | norm)"
	par="$(YMM_WORKERS=${NATIVE_WORKERS:-4} $to "$work/$name/prog" </dev/null 2>&1; echo "rc=$?")"
	par="$(printf '%s\n' "$par" | norm | sort)"
	cd "$here" || exit 1
	if [ "$vm" = "$nat" ]; then pass=$((pass + 1)); else
		echo "FAIL $name"; printf '%s\n' "$nat" | diff - <(printf '%s\n' "$vm") | head -8; fail=$((fail + 1))
	fi
	if [ "$(printf '%s\n' "$vm" | sort)" = "$par" ]; then parok=$((parok + 1)); else
		parbad="$parbad $name"; if [ -n "${VERBOSE:-}" ]; then echo "PARALLEL-DIFF $name"; printf '%s\n' "$par" | diff - <(printf '%s\n' "$vm" | sort) | head -6; fi
	fi
done
echo "concurrency native lane: $pass same as the VM, $fail differ, $refused refused, $vmo vm-only"
echo "parallel lane (${NATIVE_WORKERS:-4} workers, same lines in any order): $parok same${parbad:+, order- or schedule-dependent:$parbad}"
[ $fail = 0 ]
