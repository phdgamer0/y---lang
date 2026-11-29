#!/bin/bash
# Run the differential checker over a folder (or a bundle, see split.py) and print every program that is not `pass`.
# usage: scripts/hunt/chk.sh <folder | file.bundle> [extra checker args]
# Scratch: $HUNT (default: the shared work partition). Run from the repository root.
set -u
HUNT="${HUNT:-/run/media/phd/New Volume1/ymm-work/hunt-tp}"
export YMM_CHECK_SCRATCH="${YMM_CHECK_SCRATCH:-/run/media/phd/New Volume1/ymm-work/transpile_check}"
export TMPDIR="$PWD/build/tmp"
mkdir -p "$TMPDIR" "$HUNT/json"
src="$1"; shift
if [ -f "$src" ] && [[ "$src" == *.bundle ]]; then
    dir="${src%.bundle}"
    python3 "$(dirname "$0")/split.py" "$src" "$dir" >/dev/null
    src="$dir"
fi
json="$HUNT/json/$(basename "$src").json"
python3 scripts/transpile_check.py --ymm build/release/ymm -j ${J:-3} --json "$json" "$@" "$src" | tail -3
python3 "$(dirname "$0")/show.py" "$json"
