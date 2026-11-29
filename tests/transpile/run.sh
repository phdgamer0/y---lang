#!/usr/bin/env bash
# Native check of tests/transpile: every program is transpiled, built at -O0 (scripts/transpile_check.py keeps the build cache)
# and its output compared with <name>.expected (the text tests/run.sh keeps for the VM). Helper modules are skipped.
#
# usage: tests/transpile/run.sh [path/to/ymm] [--update]   (--update rewrites the .expected files from the VM)
set -u
here="$(cd "$(dirname "$0")" && pwd)"
ymm="${1:-$here/../../build/release/ymm}"
[ -x "$ymm" ] || { echo "ymm binary not found: $ymm"; exit 1; }
flag="--expected --strict"
[ "${2:-}" = "--update" ] && flag="--write-expected"
[ "${2:-}" = "--update" ] || bash "$here/driver_paths.sh" "$ymm" "$here/../../build_cmake" || exit 1
exec python3 "$here/../../scripts/transpile_check.py" --ymm "$ymm" $flag "$here"
