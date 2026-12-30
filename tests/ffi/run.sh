#!/usr/bin/env bash
# FFI tests (docs/ffi.md): builds the C test library tests/ffi/ffitest.c, runs every tests/ffi/*.ymm in the VM and compares with <name>.expected.
# A strict test (first line #mode=strict) also runs as a native program (ymm -t) and must print the same.
# Skipped (exit 0) when ymm was built without libffi or no C compiler is found.
# usage: tests/ffi/run.sh [path/to/ymm] [--update]
set -u
export YMM_NO_FALLBACK=1 # strict C++ that does not compile is a failure here, not a build with the older backend
here="$(cd "$(dirname "$0")" && pwd)"
ymm="${1:-$here/../../build/release/ymm}"
[ -f "$ymm" ] || ymm="$ymm.exe"
[ -x "$ymm" ] || { echo "ymm binary not found: $ymm"; exit 1; }
ymm="$(cd "$(dirname "$ymm")" && pwd)/$(basename "$ymm")"
update=0
[ "${2:-}" = "--update" ] && update=1

work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT
to=""; command -v timeout >/dev/null && to="timeout 120"
esc="$(printf '\033')" cr="$(printf '\r')"
norm() { sed -E "s/in [0-9.e+-]+ seconds/in X seconds/; s/${esc}\[[0-9;]*m//g; s/${cr}\$//; s/ptr\(0x[0-9a-f]+\)/ptr(0xADDR)/g" | grep -v '^timeout:'; }

# does this ymm have libffi?
printf 'extern "c": {\n}\ndefine function main() -> None: {\n}\n' > "$work/probe.ymm"
if (cd "$work" && "$ymm" probe.ymm 2>&1 | grep -q "without FFI support"); then
	echo "SKIP ffi: this ymm was built without libffi"
	exit 0
fi

# the C library
cc="${CC:-}"
if [ -z "$cc" ]; then for c in cc gcc clang; do command -v $c >/dev/null && { cc=$c; break; }; done; fi
[ -n "$cc" ] || { echo "SKIP ffi: no C compiler"; exit 0; }
case "$(uname -s)" in
	Darwin*) lib=libffitest.dylib; flags="-dynamiclib"; export DYLD_LIBRARY_PATH="$work:${DYLD_LIBRARY_PATH:-}" ;;
	MINGW*|MSYS*|CYGWIN*) lib=ffitest.dll; flags="-shared"; export PATH="$work:$PATH" ;;
	*) lib=libffitest.so; flags="-shared -fPIC"; export LD_LIBRARY_PATH="$work:${LD_LIBRARY_PATH:-}" ;;
esac
$cc $flags -O1 -o "$work/$lib" "$here/ffitest.c" || { echo "FAIL: cannot build ffitest.c"; exit 1; }
cp "$here"/*.ymm "$work"/
cd "$work"

fail=0 pass=0
for f in "$here"/*.ymm; do
	name="$(basename "${f%.ymm}")"
	case "$(uname -s)" in MINGW*|MSYS*|CYGWIN*) head -1 "$f" | grep -q 'posix-only' && continue ;; esac
	out="$($to "$ymm" "$name.ymm" </dev/null 2>&1 | norm)"
	if [ $update = 1 ]; then
		printf '%s\n' "$out" > "$here/$name.expected"
		continue
	fi
	if [ "$out" != "$(norm < "$here/$name.expected")" ]; then
		echo "FAIL $name (VM): output differs from $name.expected"
		diff <(printf '%s\n' "$out") <(norm < "$here/$name.expected") | head -10
		fail=$((fail + 1))
		continue
	fi
	native=1
	case "$(uname -s)" in MINGW*|MSYS*|CYGWIN*) native=0 ;; esac # the native comparison is checked on Linux and macOS (the Windows toolchain is not verified here)
	if [ $native = 1 ] && head -1 "$name.ymm" | grep -q "^#mode=strict" && [ "${name#bad_}" = "$name" ] && ! head -3 "$name.ymm" | grep -q "no-native"; then
		if ! $to "$ymm" -t "$name.ymm" </dev/null >"$work/$name.build" 2>&1; then
			echo "FAIL $name (native): ymm -t refused it"
			head -8 "$work/$name.build"
			fail=$((fail + 1))
			continue
		fi
		exe="./$name"
		[ -x "$exe" ] || exe="./$name.exe"
		nout="$($to "$exe" </dev/null 2>&1 | norm)"
		a="$(printf '%s\n' "$out" | awk '/^warning\[/ { skip = 1 } skip { if ($0 == "") skip = 0; next } /^warning: / { next } { print }' | grep -v '^Program finished')"
		b="$(printf '%s\n' "$nout" | grep -v '^Program finished')"
		if [ "$a" != "$b" ]; then
			echo "FAIL $name (native): output differs from the VM"
			diff <(printf '%s\n' "$a") <(printf '%s\n' "$b") | head -10
			fail=$((fail + 1))
			continue
		fi
	fi
	if [ "${name#dyn_}" != "$name" ] && [ "$name" != dyn_thread_callback ]; then # the compiled forms (-c: .ymc, -c -h: .yb) run like the source
		"$ymm" -c "$name.ymm" >/dev/null 2>&1 && "$ymm" -c -h "$name.ymm" >/dev/null 2>&1
		strip() { awk '/^warning\[/ { skip = 1 } skip { if ($0 == "") skip = 0; next } /^warning: / { next } /^ *[0-9]* \|/ { next } { print }' | grep -v '^Program finished'; }
		a="$(printf '%s\n' "$out" | strip)"
		for ext in ymc yb; do
			c="$($to "$ymm" "$name.$ext" </dev/null 2>&1 | norm | strip)"
			if [ "$a" != "$c" ]; then
				echo "FAIL $name (.$ext): the compiled program prints something else"
				diff <(printf '%s\n' "$a") <(printf '%s\n' "$c") | head -6
				fail=$((fail + 1))
				continue 2
			fi
		done
	fi
	pass=$((pass + 1))
done
[ $update = 1 ] && { echo "updated"; exit 0; }
echo "ffi tests: $pass passed, $fail failed"
[ $fail = 0 ]
