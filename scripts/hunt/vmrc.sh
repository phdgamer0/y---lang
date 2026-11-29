#!/bin/bash
# For every program of a folder: the VM's exit status, output line count and first error line.
# A probe that dies early (or does not compile) tests little even when the checker says `pass`.
# usage: scripts/hunt/vmrc.sh <folder>      (run from the repository root)
Y="$PWD/build/release/ymm"
cd "$1" || exit 1
for f in *.ymm; do
    out="$(timeout 20 "$Y" "$f" 2>&1)"; rc=$?
    n="$(printf '%s\n' "$out" | wc -l)"
    err="$(printf '%s\n' "$out" | sed 's/\x1b\[[0-9;]*m//g' | grep -m1 '^error')"
    [ $rc -ne 0 ] || [ -n "$err" ] && printf '%-34s rc=%s lines=%s %s\n' "$f" "$rc" "$n" "$err"
done
true
