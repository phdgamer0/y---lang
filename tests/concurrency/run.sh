#!/usr/bin/env bash
# Conformance suite for the 1.0 concurrency semantics (docs/concurrency-proposal.md, docs/concurrency-design.md).
# Every tests/concurrency/NAME.ymm has a NAME.expected (program output followed by "rc=N").
# Header lines (before any code):
#   ~ pending: <phase and reason>   the feature is not implemented yet: the test documents the spec and is only
#                                   reported as PENDING (never a failure). Remove the line when the feature lands.
#   ~ flags: <ymm flags>            extra command line flags (for example --deterministic=0, --no-move)
#   ~ compiled: yes                 also run the .ymc and the .yb (`ymm -c`, `ymm -c -h`): same output
#   ~ stdin: a|b                    lines that arrive on stdin 0.4 s after the start (a pipe), separated by |
#   ~ native: refused               `ymm -t` (a native build) must refuse the program with "VM-only for now"
#   ~ posix-only: why                skipped (SKIP, not a failure) on Windows shells (MINGW/MSYS/CYGWIN)
# A test without "pending" must pass. With --try-pending the pending tests are run too: one that already passes is
# reported as "PENDING-PASSES" (remove its pending line), one that fails stays PENDING. Exit status 1 only for a
# failing non-pending test or a malformed test (missing .expected, pending line without a reason).
# usage: tests/concurrency/run.sh [path/to/ymm] [--try-pending | --native]
#   --native: the native lane instead (tests/concurrency/native.sh: the strict ports of strict_examples/book/ch17 run by the VM and as `ymm -t` programs, same output)
set -u
here="$(cd "$(dirname "$0")" && pwd)"
ymm="${1:-$here/../../build/release/ymm}"
[ -f "$ymm" ] || ymm="$ymm.exe"
[ -x "$ymm" ] || { echo "ymm binary not found: $ymm"; exit 1; }
ymm="$(cd "$(dirname "$ymm")" && pwd)/$(basename "$ymm")"
try=0
[ "${2:-}" = "--try-pending" ] && try=1
[ "${2:-}" = "--native" ] && exec bash "$here/native.sh" "$ymm"
to=""; command -v timeout >/dev/null && to="timeout 20"
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT
cr="$(printf '\r')"
pass=0 fail=0 pend=0 pendpass=0 bad=0
for f in "$here"/*.ymm; do
	name="$(basename "$f" .ymm)"
	exp="$here/$name.expected"
	if [ ! -f "$exp" ]; then echo "BAD $name: no $name.expected"; bad=$((bad + 1)); continue; fi
	pending="$(sed -n 's/^~ pending: *//p' "$f" | head -1)"
	flags="$(sed -n 's/^~ flags: *//p' "$f" | head -1)"
	stdin="$(sed -n 's/^~ stdin: *//p' "$f" | head -1)"
	if grep -q '^~ pending:\s*$' "$f"; then echo "BAD $name: pending line has no reason"; bad=$((bad + 1)); continue; fi
	if [ -n "$pending" ] && [ $try = 0 ]; then
		echo "PENDING $name: $pending" | cut -c1-110
		pend=$((pend + 1)); continue
	fi
	posix="$(sed -n 's/^~ posix-only: *//p' "$f" | head -1)"
	if [ -n "$posix" ]; then case "$(uname -s)" in MINGW*|MSYS*|CYGWIN*) echo "SKIP $name (posix only: $posix)" | cut -c1-110; continue ;; esac; fi
	mkdir -p "$work/$name" && cp "$f" "$work/$name/" && cd "$work/$name" || exit 1
	# shellcheck disable=SC2086
	if [ -n "$stdin" ]; then # lines (separated by |) that arrive on stdin 0.4 s after the start: the tasks must run meanwhile
		out="$( (sleep 0.4; printf '%s\n' "$stdin" | tr '|' '\n') | $to "$ymm" $flags "$name.ymm" 2>&1; echo "rc=$?")"
	else
		out="$($to "$ymm" $flags "$name.ymm" </dev/null 2>&1; echo "rc=$?")"
	fi
	out="$(printf '%s\n' "$out" | sed -E "s/${cr}\$//; s/in [0-9.e+-]+ seconds/in X seconds/")"
	if grep -q '^~ compiled: *yes' "$f" && [ -z "$stdin" ]; then # the same output from the compiled .ymc and .yb (closure capture names travel in them)
		"$ymm" -c "$name.ymm" >/dev/null 2>&1 && "$ymm" -c -h "$name.ymm" >/dev/null 2>&1
		for ext in ymc yb; do
			co="$($to "$ymm" $flags "$name.$ext" </dev/null 2>&1; echo "rc=$?")"
			co="$(printf '%s\n' "$co" | sed -E "s/${cr}\$//; s/in [0-9.e+-]+ seconds/in X seconds/; s/$name\.$ext/$name.ymm/g")"
			[ "$co" = "$out" ] || { echo "FAIL $name: the .$ext run differs from the source run"; printf '%s\n' "$co" | diff - <(printf '%s\n' "$out") | head -6; compfail=1; }
		done
	fi
	if grep -q '^~ native: *refused' "$f"; then # a native build (`-t`) of this program must be refused with the VM-only reason
		nat="$($to "$ymm" -t "$name.ymm" </dev/null 2>&1)"
		case "$nat" in *"VM-only for now"*) ;; *) echo "FAIL $name: ymm -t did not refuse with the VM-only reason"; compfail=1 ;; esac
	fi
	cd "$here" || exit 1
	if [ "$out" = "$(sed "s/${cr}\$//" "$exp")" ] && [ "${compfail:-0}" = 0 ]; then ok=1; else ok=0; fi
	compfail=0
	if [ -n "$pending" ]; then
		if [ $ok = 1 ]; then echo "PENDING-PASSES $name: remove its pending line"; pendpass=$((pendpass + 1)); else echo "PENDING $name"; pend=$((pend + 1)); fi
	elif [ $ok = 1 ]; then
		pass=$((pass + 1))
	else
		echo "FAIL $name"; printf '%s\n' "$out" | diff - "$exp" | head -8; fail=$((fail + 1))
	fi
done
echo "concurrency conformance: $pass passed, $fail failed, $pend pending, $pendpass pending-now-passing, $bad malformed"
[ $fail = 0 ] && [ $bad = 0 ]
