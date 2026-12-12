#!/usr/bin/env bash
# usage: s20_reasons.sh file...   prints the native-refusal reason of each strict file (ymm --emit-cpp --strict-report)
for f in "$@"; do printf '%s\t' "$f"; build/release/ymm --emit-cpp --strict-report "$f" -o /dev/null 2>&1 | grep -v "^warn" | head -1; done
