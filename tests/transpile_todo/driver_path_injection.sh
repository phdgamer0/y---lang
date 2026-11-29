#!/bin/bash
# usage: bash tests/transpile_todo/driver_path_injection.sh <installed ymm, e.g. build/inst/bin/ymm>
# For the installed layout `ymm -t` builds a shell command from the source path (src/yrun.cpp, `system(cmd)`).
# A file named '$(touch PWNED).ymm' runs `touch PWNED`; a path containing a double quote breaks the command.
Y=$(readlink -f "$1")
D=$(mktemp -d)
cd "$D"
echo 'define function main(): { println("hi") }' > '$(touch PWNED).ymm'
"$Y" -t '$(touch PWNED).ymm' >/dev/null 2>&1
ls PWNED && echo "BUG: command in the file name was executed"
cd /; rm -rf "$D"
