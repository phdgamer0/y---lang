#!/usr/bin/env bash
# `ymm -t --static` (cmake/static_app.cmake): a program with a built-in module and one with a kit library (tests/strict/libs/kittest) are built into
# one file each. On Linux they must have no dynamic section, and without any y-- installation they must print what the VM prints.
# The first run compiles the static core (minutes), so tests/run.sh does not start this one.
# usage: tests/static_app/run.sh [path/to/ymm]
set -u
here="$(cd "$(dirname "$0")" && pwd)"; root="$(cd "$here/../.." && pwd)"
ymm="${1:-$root/build/release/ymm}"
[ -x "$ymm" ] || { echo "ymm binary not found: $ymm"; exit 1; }
ymm="$(cd "$(dirname "$ymm")" && pwd)/$(basename "$ymm")"
case "$(uname -s)" in Linux) so=so ;; Darwin) so=dylib ;; *) echo "SKIP static programs on this system"; exit 0 ;; esac
w="$(mktemp -d)"; trap 'rm -r "$w"' EXIT
fail=0
# a y-- installation that holds the kit library as yenv would: sources with ylib.json, and the built library
lib="$w/yenv/src/y-lib-kittest"
mkdir -p "$lib" "$w/yenv/lib" "$w/yenv/src/y-lib-kit"
cp "$root"/tests/strict/libs/kittest/* "$lib"/; cp "$root/tests/strict/libs/kittest/ymmlib.hpp" "$w/yenv/src/y-lib-kit/"
echo '{"name": "kittest", "kind": "cpp", "version": "1.0.0", "module": "KitTest", "static": "full"}' > "$lib/ylib.json"
cat > "$lib/CMakeLists.txt" <<'C'
cmake_minimum_required(VERSION 3.16)
project(y-lib-kittest CXX)
set(CMAKE_CXX_STANDARD 17)
add_library(y-kittest SHARED module.cpp)
target_include_directories(y-kittest PRIVATE ${YLANG_DIR}/include ${YLANG_DIR}/include/ylang ${YLANG_DIR}/src ${YLIB_KIT_DIR})
if(APPLE)
    target_link_options(y-kittest PRIVATE -undefined dynamic_lookup)
endif()
C
cmake -S "$lib" -B "$w/libbuild" -DYLANG_DIR="$root" -DYLIB_KIT_DIR="$lib" > "$w/lib.log" 2>&1 && cmake --build "$w/libbuild" >> "$w/lib.log" 2>&1 || { tail -5 "$w/lib.log"; echo "FAIL the test library does not build"; exit 1; }
cp "$w/libbuild/liby-kittest.$so" "$w/yenv/lib/"
cat > "$w/plain.ymm" <<'Y'
#mode=strict
import Json
define function main() -> None: {
   let const d: dict[str, int] = {"a": 1, "b": 2}
   println(Json.stringify(d))
   println(Task.map([1, 2, 3], define lambda function<<>>(x: int) -> int: { return x * x }))
   try: { throw ValueError("boom") } catch ValueError as e do: { println(e.message) }
}
Y
cat > "$w/lib.ymm" <<'Y'
import KitTest
define function main(): { println(typeof(KitTest), KitTest.Add(2, 3)) }
Y
cd "$w" || exit 1
for t in plain lib; do
	YENV_HOME="$w/yenv" "$ymm" --quiet $t.ymm > $t.vm 2> /dev/null < /dev/null
	YENV_HOME="$w/yenv" "$ymm" -t --static $t.ymm > $t.log 2>&1 || { echo "FAIL $t: the static build failed"; tail -25 $t.log; fail=1; continue; }
	YENV_HOME=/nonexistent ./$t > $t.out 2>&1 < /dev/null
	cmp -s $t.vm $t.out || { echo "FAIL $t: differs from the VM"; diff $t.vm $t.out | head -5; fail=1; }
	[ -s $t.vm ] || { echo "FAIL $t: the VM printed nothing"; fail=1; }
	if [ "$so" = so ] && readelf -d $t 2>/dev/null | grep -q NEEDED; then echo "FAIL $t: needs shared libraries"; fail=1; fi
done
# a module that a program loads from its source file when it runs: no self-contained program, so no file is written
printf 'define function two(): { return 2 }\n' > part.ymm
printf 'import two from "part.ymm"\ndefine function main(): { println(two()) }\n' > parts.ymm
"$ymm" -t --static parts.ymm > parts.log 2>&1 && { echo "FAIL parts: a program that needs part.ymm at run time is built with --static"; fail=1; }
grep -q "cannot link the module 'part.ymm'" parts.log && [ ! -e parts ] || { echo "FAIL parts: no reason given, or a file written"; head -5 parts.log; fail=1; }
"$ymm" --static plain.ymm > /dev/null 2>&1 && { echo "FAIL --static without -t is accepted"; fail=1; }
[ $fail = 0 ] && echo "static programs: all pass"
exit $fail
