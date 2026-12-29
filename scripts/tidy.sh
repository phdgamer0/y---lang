#!/usr/bin/env bash
# clang-tidy over our own C++ with the rules of .clang-tidy; every finding is an error.
# usage: scripts/tidy.sh BUILD_DIR [file ...]     (BUILD_DIR: a clang build with compile_commands.json; JOBS=n)
set -u
cd "$(dirname "$0")/.." || exit 2
build="${1:?usage: scripts/tidy.sh BUILD_DIR [file ...]}"; shift
[ -f "$build/compile_commands.json" ] || { echo "no compile_commands.json in $build (configure with -DCMAKE_EXPORT_COMPILE_COMMANDS=ON)"; exit 2; }
# the files this build compiles: the ones of other systems are not in it
[ $# -gt 0 ] || mapfile -t files < <(grep -oE '"file": "[^"]+"' "$build/compile_commands.json" | cut -d'"' -f4 | grep -E "^$PWD/src/" | grep -v /third_party/ | grep "[.]cpp$" | sort -u)
[ $# -gt 0 ] && files=("$@")
out="$(mktemp)"; trap 'rm -f "$out"' EXIT
printf '%s\0' "${files[@]}" | xargs -0 -n 1 -P "${JOBS:-$(nproc)}" clang-tidy -p "$build" --quiet --extra-arg=-Wno-everything > "$out" 2>/dev/null; rc=$?
grep -E '(error|warning): .*\[[a-zA-Z0-9.,-]+\]$' "$out" | sort -u
n="$(grep -E '(error|warning): .*\[[a-zA-Z0-9.,-]+\]$' "$out" | sort -u | wc -l)"
echo "clang-tidy: ${#files[@]} files, $n findings"
[ "$n" -eq 0 ] && [ $rc -eq 0 ]
