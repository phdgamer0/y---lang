#!/usr/bin/env bash
# Libraries in strict mode (docs/libraries.md): a C++ library written with the library kit (kittest/module.cpp, kittest/ymmlib.hpp is
# a copy of y-lib-kit/ymmlib.hpp) is built here, described (YMM_LIB_DESCRIBE writes KitTest.json next to it), and then
#  ok_*.ymm   the strict checker accepts the file with the library's signatures, the VM prints <name>.expected, and the native
#             executable (ymm -t: the library is loaded through the VM value bridge) prints the same
#  vm_*.ymm   the checker accepts the file and the VM prints <name>.expected; the native backend refuses it
#  bad_*.ymm  the checker refuses the file: the diagnostics equal <name>.expected
#  nosig_*.ymm the library is installed without its description file: the file is refused with the reason
# usage: tests/strict/libs/run.sh [path/to/ymm] [--update]   (--update rewrites the .expected files from the VM / the checker)
set -u
export YMM_NO_FALLBACK=1 # strict C++ that does not compile is a failure here, not a build with the older backend
here="$(cd "$(dirname "$0")" && pwd)"
root="$(cd "$here/../../.." && pwd)"
ymm="${1:-$root/build/release/ymm}"
[ -x "$ymm" ] || { echo "ymm binary not found: $ymm"; exit 1; }
ymm="$(cd "$(dirname "$ymm")" && pwd)/$(basename "$ymm")"
update=0
[ "${2:-}" = "--update" ] && update=1
case "$(uname -s)" in
MINGW* | MSYS* | CYGWIN*) echo "SKIP strict library tests on Windows (the library is built with g++ here; the msvc jobs build the kit separately)"; exit 0 ;;
Darwin) so=dylib; shared="-dynamiclib -undefined dynamic_lookup" ;;
*) so=so; shared="-shared" ;;
esac
w="$(mktemp -d)"
trap 'rm -rf "$w"' EXIT
# MSVC proxy: a library does not get the /FI of y---lang's own targets, so every public header that spells a GCC builtin or attribute
# must include msvc_compat.hpp itself (cl has no __builtin_clz, __attribute__, __int128)
hdr=0
for h in "$root"/include/ylang/*.hpp "$root"/include/ylang/*.h; do
	case "$h" in */msvc_compat.hpp | */int128.hpp) continue ;; esac
	if grep -q "__builtin_\|__attribute__\|__int128" "$h" && ! grep -q 'include "msvc_compat.hpp"\|include "ylang/msvc_compat.hpp"' "$h"; then echo "FAIL header $h uses GCC builtins without including msvc_compat.hpp"; hdr=1; fi
done
[ $hdr = 0 ] || exit 1
${CXX:-g++} -std=c++17 -O1 -fPIC $shared -Wall -Wextra -Wno-unused-parameter -isystem "$root/include" -isystem "$root/include/ylang" -isystem "$root/src" "$here/kittest/module.cpp" -o "$w/liby-kittest.$so" || { echo "FAIL building the test library"; exit 1; }
esc="$(printf '\033')" cr="$(printf '\r')"
norm() { grep -a -v "Program finished" | sed -E "s/in [0-9.e+-]+ seconds/in X seconds/; s/${esc}\[[0-9;]*m//g; s/${cr}\$//; s#\./liby-[Kk]it[Tt]est\.(so|dylib|dll)#./liby-kittest.so#g"; } # the library file as found: name case and extension differ by platform (macOS: liby-KitTest.dylib)
to=""; command -v timeout > /dev/null && to="timeout 300"
fail=0 n=0
cp "$here"/*.ymm "$w"/
cd "$w" || exit 1
# the description file: the library describes itself when it loads
printf "import KitTest\n" > describe.ymm
YMM_LIB_DESCRIBE="$w" "$ymm" describe.ymm > /dev/null 2>&1
[ -f KitTest.json ] || { echo "FAIL: the library wrote no KitTest.json"; exit 1; }
# the native builds are the slow part: YMM_TEST_JOBS at once
export to ymm
[ $update = 1 ] || ls ok_*.ymm | xargs -P "${YMM_TEST_JOBS:-1}" -I{} ${YMM_SLOT:-} bash -c '$to "$ymm" -t "$1" > "${1%.ymm}.build.log" 2>&1' _ {}
for f in ok_*.ymm bad_*.ymm vm_*.ymm; do
	name="${f%.ymm}"
	n=$((n + 1))
	case "$name" in
	ok_*)
		out="$($to "$ymm" "$f" 2>&1 </dev/null | norm)"
		if [ $update = 1 ]; then printf '%s\n' "$out" > "$here/$name.expected"; continue; fi
		if [ "$out" != "$(norm < "$here/$name.expected")" ]; then
			echo "FAIL $name: the VM output differs from $name.expected"; diff <(printf '%s\n' "$out") <(norm < "$here/$name.expected") | head -10; fail=1; continue
		fi
		rep="$("$ymm" --emit-cpp --strict-report "$f" -o /dev/null 2>&1 </dev/null | grep '^strict-native')"
		[ "$rep" = "strict-native: yes" ] || { echo "FAIL $name: not on the native backend ($rep)"; fail=1; continue; }
		grep -q "^Successfully built native executable" "$name.build.log" || { echo "FAIL $name: native build"; tail -5 "$name.build.log"; fail=1; continue; }
		nat="$($to "./$name" 2>&1 </dev/null | norm)"
		[ "$nat" = "$out" ] || { echo "FAIL $name: the native output differs from the VM's"; diff <(printf '%s\n' "$out") <(printf '%s\n' "$nat") | head -10; fail=1; }
		;;
	vm_*)
		out="$($to "$ymm" "$f" 2>&1 </dev/null | norm)"
		if [ $update = 1 ]; then printf '%s\n' "$out" > "$here/$name.expected"; continue; fi
		[ "$out" = "$(norm < "$here/$name.expected")" ] || { echo "FAIL $name: the VM output differs from $name.expected"; diff <(printf '%s\n' "$out") <(norm < "$here/$name.expected") | head -10; fail=1; continue; }
		rep="$("$ymm" --emit-cpp --strict-report "$f" -o /dev/null 2>&1 </dev/null | grep '^strict-native')"
		case "$rep" in "strict-native: no"*) ;; *) echo "FAIL $name: expected the native backend to refuse ($rep)"; fail=1 ;; esac
		;;
	bad_*)
		out="$($to "$ymm" "$f" 2>&1 </dev/null | norm | sed -E 's/\.ymm([^A-Za-z0-9_]|$)/.Y\1/g')"
		if [ $update = 1 ]; then printf '%s\n' "$out" > "$here/$name.expected"; continue; fi
		[ "$out" = "$(cat "$here/$name.expected")" ] || { echo "FAIL $name: diagnostics differ from $name.expected"; diff <(printf '%s\n' "$out") "$here/$name.expected" | head -10; fail=1; }
		;;
	esac
done
# the library without its description file: refused, with the reason
mkdir nosig && cp "liby-kittest.$so" nosig/ && cp "$here"/nosig_kittest.ymm nosig/ && (cd nosig && out="$($to "$ymm" nosig_kittest.ymm 2>&1 </dev/null | norm | sed -E 's/\.ymm([^A-Za-z0-9_]|$)/.Y\1/g')"; if [ $update = 1 ]; then printf '%s\n' "$out" > "$here/nosig_kittest.expected"; else [ "$out" = "$(cat "$here/nosig_kittest.expected")" ] || { echo "FAIL nosig_kittest: diagnostics differ"; diff <(printf '%s\n' "$out") "$here/nosig_kittest.expected" | head; exit 1; }; fi) || fail=1
# the manifest form: the same rows in ylib.json (a `signatures` array), no <Module>.json
mkdir manifest && cp "liby-kittest.$so" manifest/ && cp "$here"/ok_manifest.ymm manifest/ && cp "$here"/ylib.json manifest/ && (cd manifest && out="$($to "$ymm" ok_manifest.ymm 2>&1 </dev/null | norm)"; if [ $update = 1 ]; then printf '%s\n' "$out" > "$here/ok_manifest.expected"; else [ "$out" = "$(norm < "$here/ok_manifest.expected")" ] || { echo "FAIL ok_manifest: output differs"; diff <(printf '%s\n' "$out") <(norm < "$here/ok_manifest.expected") | head; exit 1; }; fi) || fail=1
# a manifest with a `modules` list: the entry of the imported module is used
mkdir multi && cp "liby-kittest.$so" multi/ && cp "$here"/ok_multi.ymm multi/ && cp "$here"/multi/ylib.json multi/ && (cd multi && out="$($to "$ymm" ok_multi.ymm 2>&1 </dev/null | norm)"; if [ $update = 1 ]; then printf '%s\n' "$out" > "$here/ok_multi.expected"; else [ "$out" = "$(norm < "$here/ok_multi.expected")" ] || { echo "FAIL ok_multi: output differs"; diff <(printf '%s\n' "$out") <(norm < "$here/ok_multi.expected") | head; exit 1; }; fi) || fail=1
# a library with the name of a built-in module wins, in the checker, the VM and the native build (owner, 2026-12-23)
mkdir shadow && ${CXX:-g++} -std=c++17 -O1 -fPIC $shared -w -isystem "$root/include" -isystem "$root/include/ylang" -isystem "$root/src" -I"$here/kittest" "$here/shadow/module.cpp" -o "shadow/liby-csv.$so" && cp "$here"/shadow/*.ymm shadow/ && (cd shadow && YMM_LIB_DESCRIBE="$PWD" "$ymm" ok_shadow.ymm > /dev/null 2>&1
	printf 'import Csv\ndefine function main(): { println(Csv.Origin()) }\n' > d.ymm && YMM_LIB_DESCRIBE="$PWD" "$ymm" d.ymm > /dev/null 2>&1
	want="$(cat "$here/shadow/ok_shadow.expected")"
	[ "$("$ymm" --quiet ok_shadow.ymm 2>&1 </dev/null)" = "$want" ] || { echo "FAIL shadow: the VM did not take the library"; "$ymm" --quiet ok_shadow.ymm 2>&1 | head -5; exit 1; }
	$to "$ymm" -t ok_shadow.ymm > build.log 2>&1 && [ "$(./ok_shadow 2>&1)" = "$want" ] || { echo "FAIL shadow: the native build did not take the library"; tail -5 build.log; exit 1; }
	"$ymm" --quiet bad_shadow.ymm 2>&1 | grep -q "parse" && ! "$ymm" --quiet bad_shadow.ymm > /dev/null 2>&1 || { echo "FAIL shadow: a function of the built-in module is still there"; exit 1; }) || fail=1
# an outdated library is refused also when an up-to-date one was loaded before it (the stamp is a "unique" symbol on Linux: dlsym gives the first library's)
if [ "$(uname -s)" = Linux ]; then
	mkdir stale && cp "liby-kittest.$so" stale/ && (cd stale
		printf 'struct S { unsigned v[5]; };\nextern "C" { __attribute__((visibility("default"), used)) inline const S ylang_abi_stamp = {{1, 1, 1, 1, 1}}; void YlangLoadModule() { __builtin_trap(); } }\n' > stale.cpp
		${CXX:-g++} -std=c++17 -fPIC $shared stale.cpp -o "liby-stale.$so" || exit 1
		printf 'import KitTest\nimport Stale\n' > two.ymm; printf 'import Stale\n' > one.ymm
		for f in one two; do "$ymm" $f.ymm 2>&1 | grep -q "'Stale' .* was built for ABI 1 " || { echo "FAIL stale: $f.ymm did not refuse the outdated library"; exit 1; }; done) || fail=1
fi
# a library is found in $YENV_HOME/lib too (yenv's second installs), not only in ~/.yenv/lib
mkdir -p yh/lib/ymm yhp && cp "liby-kittest.$so" yh/lib/ && printf 'define function twice(x): { return x * 2 }\n' > yh/lib/ymm/twicer.ymm && (cd yhp
	printf 'import KitTest\nimport "twicer.ymm"\ndefine function main(): { println(twicer.twice(21)) }\n' > yh.ymm
	[ "$(YENV_HOME="$PWD/../yh" "$ymm" --quiet yh.ymm 2>/dev/null </dev/null)" = 42 ] || { echo "FAIL yenv_home: a library in \$YENV_HOME/lib is not found"; exit 1; }
	HOME="$PWD" "$ymm" --quiet yh.ymm >/dev/null 2>&1 </dev/null && { echo "FAIL yenv_home: found without YENV_HOME"; exit 1; }; exit 0) || exit 1
[ $fail = 0 ] && echo "strict library tests: $n programs pass (checker, vm, native)"
exit $fail
