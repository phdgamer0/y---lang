#!/bin/bash
# Predicate for reduce.py: exit 0 when the program runs in the VM (no compile error) and the native build
# prints something else (stdout + exit status), or the generated C++ does not compile.
# usage: differs.sh [-g PATTERN] prog.ymm    -g: the VM's stderr+stdout must also match PATTERN (e.g. a VM syntax error to keep)
# Environment: REPO (repository root, default $PWD), HUNT (scratch), CPPERR=1 (a C++ compile error is not the problem looked for),
#   VMPAT / NATPAT (grep patterns the VM / native stdout must still match, to stay on one symptom while reducing).
REPO="${REPO:-$PWD}"; HUNT="${HUNT:-/run/media/phd/New Volume1/ymm-work/hunt-tp}"
pat=""; [ "$1" = "-g" ] && { pat="$2"; shift 2; }
f="$(realpath "$1")"; d="$(dirname "$f")"; b="$(basename "$f" .ymm)"
cd "$d" || exit 1
vm="$(timeout ${VMT:-6} "$REPO/build/release/ymm" "$b.ymm" 2>"$d/$b.vmerr" | grep -av '^Program finished'; echo "rc=${PIPESTATUS[0]}")"
if [ -n "$pat" ]; then grep -q -- "$pat" "$d/$b.vmerr"; exit $?; fi
grep -q "could not compile\|SyntaxError\|undefined-name" "$d/$b.vmerr" && exit 1 # an undefined name is an artifact of the reduction
[ "${vm##*rc=}" = "124" ] && exit 1
[ -n "${VMPAT:-}" ] && { printf '%s\n' "$vm" | grep -aq -- "$VMPAT" || exit 1; }
[ -n "${VMONLY:-}" ] && exit 0   # VMONLY=1: reduce on the VM's symptom alone (fast), check the native side afterwards
S="$HUNT/one"; F="-w -O0 -std=c++17 -fPIE -DYLANG_NO_HEAVY_INCLUDES -I$REPO/include/ylang -I$REPO/include -I$REPO/src"
export TMPDIR="$REPO/build/tmp"
timeout 60 "$REPO/build/release/ymm" --emit-cpp "$b.ymm" -o "$d/$b.cpp" 2>/dev/null || exit 1
timeout 300 c++ $F -I"$S/pch/_O0" -include pch.hpp "$d/$b.cpp" -o "$d/$b.bin" -no-pie -rdynamic -Wl,-rpath,"$REPO/build/release" "$REPO/build/release/libylang_core.so" -lm -ldl -lrt 2>/dev/null || exit ${CPPERR:-0}
[ -n "${CPPONLY:-}" ] && exit 1   # CPPONLY=1: only a C++ compile error counts
nat="$(timeout 6 "$d/$b.bin" 2>/dev/null; echo "rc=$?")"
[ "${nat##*rc=}" = "124" ] && exit 1 # a native run that does not end is an artifact of the reduction
[ -n "${NATPAT:-}" ] && { printf '%s\n' "$nat" | grep -aq -- "$NATPAT" || exit 1; }
[ -n "${NATNOT:-}" ] && { printf "%s\n" "$nat" | grep -aq -- "$NATNOT" && exit 1; }
[ "$vm" != "$nat" ]
