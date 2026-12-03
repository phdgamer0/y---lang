#!/bin/bash
# Reduce one generated program that differs. usage: scripts/hunt/red.sh prog.ymm name [VMPAT [NATPAT]]
# Result: $HUNT/red/<name>.ymm. C++ compile errors do not count unless CPPERR=0 is set by the caller.
HUNT="${HUNT:-/run/media/phd/New Volume1/ymm-work/hunt-tp}"
mkdir -p "$HUNT/red/$2"
REPO="$PWD" NATNOT="${NATNOT:-}" VMONLY="${VMONLY:-}" CPPONLY="${CPPONLY:-}" CPPERR="${CPPERR:-1}" VMPAT="${3:-}" NATPAT="${4:-}" python3 scripts/hunt/reduce.py "$1" "$HUNT/red/$2/$2.ymm" -- bash scripts/hunt/differs.sh
