#!/usr/bin/env bash
# y-ffi-gen tests (docs/ffi.md, "Generating declarations"):
#   cases/NAME.h [+ NAME.args]  the generated file must equal cases/NAME.expected, and must pass the strict checker (ymm -c)
#   sys/NAME.args + NAME.rx     a system header (<math.h> ...): every line of NAME.rx is a regex that some output line must match
#   e2e/                        bindings generated from genlib.h, then programs run against the built library: VM, and native (ymm -t) for e2e_native
# Skipped (exit 0) when no C compiler is found; the end-to-end part is also skipped when ymm has no libffi.
# usage: tests/ffi_gen/run.sh [path/to/ymm] [--update]
set -u
export YMM_NO_FALLBACK=1 # strict C++ that does not compile is a failure here, not a build with the older backend
here="$(cd "$(dirname "$0")" && pwd)"
root="$here/../.."
ymm="${1:-$root/build/release/ymm}"
[ -f "$ymm" ] || ymm="$ymm.exe"
[ -x "$ymm" ] || { echo "ymm binary not found: $ymm"; exit 1; }
ymm="$(cd "$(dirname "$ymm")" && pwd)/$(basename "$ymm")"
update=0
[ "${2:-}" = "--update" ] && update=1
gen="$root/tools/y-ffi-gen/y-ffi-gen.ymm"

cc="${CC:-}"
if [ -z "$cc" ]; then for c in cc gcc clang; do command -v $c >/dev/null && { cc=$c; break; }; done; fi
[ -n "$cc" ] || { echo "SKIP ffi_gen: no C compiler"; exit 0; }

work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT
to=""; command -v timeout >/dev/null && to="timeout 300"
cr="$(printf '\r')"
clean() { sed -E "s/${cr}\$//" | grep -v '^Program finished'; }
# the tool: arguments on the command line, output in a file (or stdout)
gen_to() { # gen_to OUTFILE ARGS...   (runs in $here so header paths in the output are the same everywhere)
	local out="$1"; shift
	(cd "$here" && $to "$ymm" "$gen" -- "$@" </dev/null >"$out" 2>"$work/gen.err")
}

fail=0 pass=0

# ---- header cases
for h in "$here"/cases/*.h; do
	name="$(basename "${h%.h}")"
	argv=(--lib "$name") # the .args files hold regexes: read them as words without globbing
	[ -f "$here/cases/$name.args" ] && read -r -a argv < "$here/cases/$name.args"
	if ! gen_to "$work/$name.out" cases/$name.h "${argv[@]}"; then
		echo "FAIL $name: the tool failed"; head -5 "$work/gen.err"; fail=$((fail + 1)); continue
	fi
	clean < "$work/$name.out" > "$work/$name.ymm"
	if [ $update = 1 ]; then cp "$work/$name.ymm" "$here/cases/$name.expected"; continue; fi
	if ! diff -u "$here/cases/$name.expected" "$work/$name.ymm" > "$work/$name.diff"; then
		echo "FAIL $name: output differs from cases/$name.expected"; head -12 "$work/$name.diff"; fail=$((fail + 1)); continue
	fi
	if ! (cd "$work" && "$ymm" -c "$name.ymm" 2>&1 | grep -q "Successfully compiled"); then
		echo "FAIL $name: the generated file does not pass the strict checker"; (cd "$work" && "$ymm" -c "$name.ymm" 2>&1 | grep -A4 '^error' | head -8); fail=$((fail + 1)); continue
	fi
	pass=$((pass + 1))
done

# ---- the tool built natively (ymm -t) prints the same as the VM run
if [ $update = 0 ] && [ "$(uname -s | cut -c1-5)" != MINGW ]; then
	if ! (cd "$work" && ${to:+timeout 1200} "$ymm" -t "$gen" -o "$work/y-ffi-gen.bin" </dev/null >"$work/native.build" 2>&1); then
		grep -q "^error" "$work/native.build" && why="refused the tool" || why="did not finish (time limit or killed)" # about 200 s of C++ compilation
		echo "FAIL native: ymm -t $why"; grep -A6 "^error" "$work/native.build" | head -8; fail=$((fail + 1))
	else
		nbad=0
		for h in "$here"/cases/*.h; do
			name="$(basename "${h%.h}")"
			argv=(--lib "$name")
			[ -f "$here/cases/$name.args" ] && read -r -a argv < "$here/cases/$name.args"
			nout="$(cd "$here" && "$work/y-ffi-gen.bin" -- cases/$name.h "${argv[@]}" </dev/null 2>&1 | clean)"
			[ "$nout" = "$(clean < "$here/cases/$name.expected")" ] || { echo "FAIL $name (native tool): output differs from cases/$name.expected"; nbad=1; }
		done
		[ $nbad = 0 ] && pass=$((pass + 1)) || fail=$((fail + 1))
	fi
fi

# ---- system headers
for a in "$here"/sys/*.args; do
	[ -f "$a" ] || continue
	name="$(basename "${a%.args}")"
	read -r -a argv < "$a"
	if ! gen_to "$work/$name.out" "${argv[@]}"; then
		echo "FAIL $name: the tool failed"; head -5 "$work/gen.err"; fail=$((fail + 1)); continue
	fi
	clean < "$work/$name.out" > "$work/$name.ymm"
	[ $update = 1 ] && continue
	bad=0
	while IFS= read -r rx; do
		[ -n "$rx" ] || continue
		grep -Eq -- "$rx" "$work/$name.ymm" || { echo "FAIL $name: no output line matches: $rx"; bad=1; }
	done < "$here/sys/$name.rx"
	if [ $bad = 0 ] && ! (cd "$work" && "$ymm" -c "$name.ymm" 2>&1 | grep -q "Successfully compiled"); then
		echo "FAIL $name: the generated file does not pass the strict checker"; bad=1
	fi
	[ $bad = 0 ] && pass=$((pass + 1)) || fail=$((fail + 1))
done

# ---- end to end
probe() { printf 'extern "c": {\n}\ndefine function main() -> None: {\n}\n' > "$work/probe.ymm"; (cd "$work" && "$ymm" probe.ymm 2>&1 | grep -q "without FFI support") && return 1; return 0; }
if [ $update = 0 ]; then
	if ! probe; then
		echo "SKIP ffi_gen end-to-end: this ymm was built without libffi"
	else
		case "$(uname -s)" in
			Darwin*) lib=libgenlib.dylib; flags="-dynamiclib"; export DYLD_LIBRARY_PATH="$work:${DYLD_LIBRARY_PATH:-}" ;;
			MINGW*|MSYS*|CYGWIN*) lib=genlib.dll; flags="-shared"; export PATH="$work:$PATH" ;;
			*) lib=libgenlib.so; flags="-shared -fPIC"; export LD_LIBRARY_PATH="$work:${LD_LIBRARY_PATH:-}" ;;
		esac
		if ! $cc $flags -O1 -I"$here/e2e" -o "$work/$lib" "$here/e2e/genlib.c"; then
			echo "FAIL e2e: cannot build genlib.c"; fail=$((fail + 1))
		else
			e2e_ok=1
			gen_to "$work/genlib_bindings.ymm" e2e/genlib.h --lib genlib && \
			gen_to "$work/genlib_scalar_bindings.ymm" e2e/genlib.h --lib genlib --only '^(gl_add|gl_scale|gl_name|gl_count|gl_is_even|gl_divmod|gl_next_color|GL_.*)$' && \
			gen_to "$work/genlib_bindings_dyn.ymm" e2e/genlib.h --lib genlib --dynamic || { echo "FAIL e2e: the tool failed"; head -5 "$work/gen.err"; e2e_ok=0; fail=$((fail + 1)); }
			if [ $e2e_ok = 1 ]; then
				cp "$here"/e2e/*.ymm "$work"/
				for f in "$here"/e2e/e2e_*.ymm; do
					name="$(basename "${f%.ymm}")"
					out="$(cd "$work" && $to "$ymm" "$name.ymm" </dev/null 2>&1 | clean)"
					a="$(printf '%s\n' "$out" | awk '/^warning\[/ { skip = 1 } skip { if ($0 == "") skip = 0; next } /^warning: / { next } { print }')"
					if [ "$a" != "$(clean < "$here/e2e/$name.expected")" ]; then
						echo "FAIL $name (VM): output differs from e2e/$name.expected"
						diff <(printf '%s\n' "$a") <(clean < "$here/e2e/$name.expected") | head -10
						fail=$((fail + 1)); continue
					fi
					if [ "$name" = e2e_native ] && [ "$(uname -s | cut -c1-5)" != MINGW ]; then
						if ! (cd "$work" && $to "$ymm" -t "$name.ymm" -o "$name.bin" </dev/null >"$work/$name.build" 2>&1); then
							echo "FAIL $name (native): ymm -t refused it"; head -8 "$work/$name.build"; fail=$((fail + 1)); continue
						fi
						nout="$(cd "$work" && ./$name.bin </dev/null 2>&1 | clean)"
						if [ "$a" != "$nout" ]; then
							echo "FAIL $name (native): output differs from the VM"
							diff <(printf '%s\n' "$a") <(printf '%s\n' "$nout") | head -10
							fail=$((fail + 1)); continue
						fi
					fi
					pass=$((pass + 1))
				done
			fi
		fi
	fi
fi
[ $update = 1 ] && { echo "updated"; exit 0; }
echo "ffi_gen tests: $pass passed, $fail failed"
[ $fail = 0 ]
