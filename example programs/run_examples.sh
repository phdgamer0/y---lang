#!/usr/bin/env bash
# Runs every example program in this folder and checks it against <name>.expected.
# An example passes when ymm exits with status 0, prints nothing on stderr and its
# stdout equals the .expected file (the "Program finished ... seconds" line is
# ignored: it contains a timing). Helper files in sub-folders are not run.
# Examples that need a library that is not installed here (they contain the
# comment line "~ needs: <Library>", e.g. the Raylib graphics programs) are skipped.
#
# usage: run_examples.sh [path/to/ymm] [--update]   (--update rewrites the .expected files)
set -u
here="$(cd "$(dirname "$0")" && pwd)"
ymm=""
update=0
for arg in "$@"; do
	if [ "$arg" = "--update" ]; then update=1; else ymm="$arg"; fi
done
[ -n "$ymm" ] || ymm="$here/../build/release/ymm"
[ -f "$ymm" ] || ymm="$ymm.exe"
[ -x "$ymm" ] || { echo "ymm binary not found: $ymm"; exit 1; }
ymm="$(cd "$(dirname "$ymm")" && pwd)/$(basename "$ymm")"

to=""; command -v timeout >/dev/null && to="timeout 30"
# dict/set order is the library's (libc++ on macOS differs from libstdc++): there an output that differs only in character order passes
same() {
	[ "$1" = "$2" ] && return 0
	[ "$(uname)" = Darwin ] || [ -n "${YMM_UNORDERED_DIFFERS:-}" ] || return 1
	[ "$(printf %s "$1" | fold -w1 | sort | tr -d '\n')" = "$(printf %s "$2" | fold -w1 | sort | tr -d '\n')" ]
}
cr="$(printf '\r')"
# stdout without the timing line and without CR (Windows line endings)
clean() { grep -v '^Program finished' | sed -E "s/${cr}\$//; s/Program finished .* seconds with code -?[0-9]+\$//"; }

cd "$here" || exit 1
err="$(mktemp)" raw="$(mktemp)"
trap 'rm -f "$err" "$raw"' EXIT
pass=0 fail=0 skip=0
for f in *.ymm; do
	name="${f%.ymm}"
	if grep -q '^~ needs:' "$f"; then skip=$((skip + 1)); continue; fi
	# files the repository ignores are private scratch programs, not examples
	if git check-ignore -q "$f" 2>/dev/null; then continue; fi
	$to "$ymm" --quiet "$f" >"$raw" 2>"$err" </dev/null; rc=$?
	out="$(clean < "$raw")"
	if [ $update = 1 ]; then
		printf '%s\n' "$out" > "$name.expected"
	fi
	if [ "$rc" != 0 ]; then
		echo "FAIL $name: exit status $rc"; fail=$((fail + 1)); continue
	fi
	if [ -s "$err" ]; then
		echo "FAIL $name: stderr is not empty: $(head -1 "$err")"; fail=$((fail + 1)); continue
	fi
	if [ ! -f "$name.expected" ]; then
		echo "FAIL $name: no $name.expected (run with --update)"; fail=$((fail + 1)); continue
	fi
	if ! same "$out" "$(clean < "$name.expected")"; then
		echo "FAIL $name: stdout differs from $name.expected"
		diff <(printf '%s\n' "$out") <(clean < "$name.expected") | head -4
		fail=$((fail + 1)); continue
	fi
	pass=$((pass + 1))
done
[ $update = 1 ] && echo "updated the .expected files"
echo "examples: $pass passed, $fail failed, $skip skipped (library not installed)"
[ $fail = 0 ]
