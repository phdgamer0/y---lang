#!/usr/bin/env bash
# Libraries in strict mode (docs/libraries.md): a C++ library written with the library kit (kittest/module.cpp, kittest/ymmlib.hpp is
# a copy of y-lib-kit/ymmlib.hpp) is built here, described (YMM_LIB_DESCRIBE writes KitTest.json next to it), and then
#  ok_*.ymm   the strict checker accepts the file with the library's signatures, the VM prints <name>.expected, and the native
#             executable (ymm -t: the library is loaded through the VM value bridge) prints the same
#  vm_*.ymm   the checker accepts the file and the VM prints <name>.expected; the native backend refuses it
#  plain_*.ymm a file without #mode=strict: the VM prints <name>.expected and the native executable the same
#  bad_*.ymm  the checker refuses the file: the diagnostics equal <name>.expected
#  nosig_*.ymm the library is installed without its description file: the file is refused with the reason
# Two lanes on Linux: the library as usual, and compiled with -DYLANG_LIBRARY -DYLANG_HOST_TABLE (what a library is on Windows: the functions and shared variables of ymm
# come from its table, library_host.hpp). On Windows (git's bash with cl, or MSYS2 with g++) the library is built by that compiler and the one lane is that.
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
win=0 table=0 pre=liby-
case "$(uname -s)" in
MINGW* | MSYS* | CYGWIN*) win=1 so=dll pre=y- shared="-shared" libflags0="-DYLANG_LIBRARY -DNOMINMAX -DWIN32_LEAN_AND_MEAN" # cl if it is found (Visual Studio), else g++ (MSYS2)
	if command -v cl > /dev/null; then export MSYS2_ARG_CONV_EXCL='*' MSYS_NO_PATHCONV=1; else command -v g++ > /dev/null || { echo "FAIL: neither cl nor g++ is found"; exit 1; }; fi ;;
Darwin) so=dylib; shared="-dynamiclib -undefined dynamic_lookup" ;;
*) so=so; shared="-shared"; table=1 ;;
esac
ws=()
trap 'cd /; rm -rf "${ws[@]}"' EXIT
# MSVC proxy: a library does not get the /FI of y---lang's own targets, so every public header that spells a GCC builtin or attribute
# must include msvc_compat.hpp itself (cl has no __builtin_clz, __attribute__, __int128)
hdr=0
for h in "$root"/include/ylang/*.hpp "$root"/include/ylang/*.h; do
	case "$h" in */msvc_compat.hpp | */int128.hpp) continue ;; esac
	if grep -q "__builtin_\|__attribute__\|__int128" "$h" && ! grep -q 'include "msvc_compat.hpp"\|include "ylang/msvc_compat.hpp"' "$h"; then echo "FAIL header $h uses GCC builtins without including msvc_compat.hpp"; hdr=1; fi
done
[ $hdr = 0 ] || exit 1
# mk OUT.EXT SOURCE [warning options; on Windows what is added to the command of cl, such as a .lib]: a library, with $libflags (the lane) added
mk() {
	local out=$1 src=$2 warn=${3:--Wall -Wextra -Wno-unused-parameter}
	if [ $win = 1 ] && command -v cl > /dev/null; then # the options yenv gives a library on Windows
		local d
		d="$(dirname "$out")"; local m; m="$(cygpath -m "$root")"
		(cd "$d" && cl -nologo -std:c++17 -O1 -EHsc -LD -MD -bigobj -Zc:__cplusplus -utf-8 -w -DYLANG_LIBRARY -DNOMINMAX -DWIN32_LEAN_AND_MEAN "-I$m/include" "-I$m/include/ylang" "-I$m/src" "-I$(cygpath -m "$here")/kittest" "$(cygpath -m "$src")" "-Fe:$(cygpath -m "$out")" "-Fo:$(cygpath -m "$d")/" ${3:-} > "$out.log" 2>&1) || { tail -20 "$out.log"; return 1; }
	else
		${CXX:-g++} -std=c++17 -O1 -fPIC $shared $warn ${libflags0:-} $libflags -isystem "$root/include" -isystem "$root/include/ylang" -isystem "$root/src" -I"$here/kittest" "$src" -o "$out"
	fi
}
esc="$(printf '\033')" cr="$(printf '\r')"
norm() { grep -a -v "Program finished" | sed -E "s/in [0-9.e+-]+ seconds/in X seconds/; s/${esc}\[[0-9;]*m//g; s/${cr}\$//; s#\./(lib)?y-[Kk]it[Tt]est\.(so|dylib|dll)#./liby-kittest.so#g"; } # the library file as found: name case and extension differ by platform (macOS: liby-KitTest.dylib)
lane() { # lane NAME: everything below, with the library built as the lane says
	local lane=$1 libflags=${2:-} w fail n to
	to=""; command -v timeout > /dev/null && to="timeout 300"
	fail=0 n=0
	w="$(mktemp -d)"; [ $win = 1 ] && w="$(cygpath -m "$w")"; ws+=("$w")
	mk "$w/${pre}kittest.$so" "$here/kittest/module.cpp" || { echo "FAIL building the test library ($lane)"; return 1; }
	cp "$here"/*.ymm "$w"/
	cd "$w" || exit 1
	# the description file: the library describes itself when it loads
	printf "import KitTest\n" > describe.ymm
	YMM_LIB_DESCRIBE="$w" "$ymm" describe.ymm > /dev/null 2>&1
	[ -f KitTest.json ] || { echo "FAIL: the library wrote no KitTest.json"; return 1; }
	# the native builds are the slow part: YMM_TEST_JOBS at once
	export to ymm
	[ $update = 1 ] || ls ok_*.ymm plain_*.ymm | xargs -P "${YMM_TEST_JOBS:-1}" -I{} ${YMM_SLOT:-} bash -c '$to "$ymm" -t "$1" > "${1%.ymm}.build.log" 2>&1' _ {}
	for f in ok_*.ymm bad_*.ymm vm_*.ymm plain_*.ymm; do
		name="${f%.ymm}"
		n=$((n + 1))
		case "$name" in
		ok_* | plain_*)
			out="$($to "$ymm" "$f" 2>&1 </dev/null | norm)"
			if [ $update = 1 ]; then printf '%s\n' "$out" > "$here/$name.expected"; continue; fi
			if [ "$out" != "$(norm < "$here/$name.expected")" ]; then
				echo "FAIL $name: the VM output differs from $name.expected"; diff <(printf '%s\n' "$out") <(norm < "$here/$name.expected") | head -10; fail=1; continue
			fi
			rep="strict-native: yes"; [ "${name#ok_}" = "$name" ] || rep="$("$ymm" --emit-cpp --strict-report "$f" -o /dev/null 2>&1 </dev/null | grep '^strict-native')"
			[ $win = 1 ] && case "$rep" in "strict-native: no: concurrency"* | "strict-native: no: "*"type Mutex["*) continue ;; esac # tasks and locks are VM-only on Windows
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
			[ "$out" = "$(tr -d "\r" < "$here/$name.expected")" ] || { echo "FAIL $name: diagnostics differ from $name.expected"; diff <(printf '%s\n' "$out") "$here/$name.expected" | head -10; fail=1; }
			;;
		esac
	done
	# the library without its description file: refused, with the reason
	mkdir nosig && cp "${pre}kittest.$so" nosig/ && cp "$here"/nosig_kittest.ymm nosig/ && (cd nosig && out="$($to "$ymm" nosig_kittest.ymm 2>&1 </dev/null | norm | sed -E 's/\.ymm([^A-Za-z0-9_]|$)/.Y\1/g')"; if [ $update = 1 ]; then printf '%s\n' "$out" > "$here/nosig_kittest.expected"; else [ "$out" = "$(tr -d "\r" < "$here/nosig_kittest.expected")" ] || { echo "FAIL nosig_kittest: diagnostics differ"; diff <(printf '%s\n' "$out") "$here/nosig_kittest.expected" | head; exit 1; }; fi) || fail=1
	# the manifest form: the same rows in ylib.json (a `signatures` array), no <Module>.json
	mkdir manifest && cp "${pre}kittest.$so" manifest/ && cp "$here"/ok_manifest.ymm manifest/ && cp "$here"/ylib.json manifest/ && (cd manifest && out="$($to "$ymm" ok_manifest.ymm 2>&1 </dev/null | norm)"; if [ $update = 1 ]; then printf '%s\n' "$out" > "$here/ok_manifest.expected"; else [ "$out" = "$(norm < "$here/ok_manifest.expected")" ] || { echo "FAIL ok_manifest: output differs"; diff <(printf '%s\n' "$out") <(norm < "$here/ok_manifest.expected") | head; exit 1; }; fi) || fail=1
	# a manifest with a `modules` list: the entry of the imported module is used
	mkdir multi && cp "${pre}kittest.$so" multi/ && cp "$here"/ok_multi.ymm multi/ && cp "$here"/multi/ylib.json multi/ && (cd multi && out="$($to "$ymm" ok_multi.ymm 2>&1 </dev/null | norm)"; if [ $update = 1 ]; then printf '%s\n' "$out" > "$here/ok_multi.expected"; else [ "$out" = "$(norm < "$here/ok_multi.expected")" ] || { echo "FAIL ok_multi: output differs"; diff <(printf '%s\n' "$out") <(norm < "$here/ok_multi.expected") | head; exit 1; }; fi) || fail=1
	# a library with the name of a built-in module wins, in the checker, the VM and the native build (owner, 2026-12-23)
	mkdir shadow && mk "$w/shadow/${pre}csv.$so" "$here/shadow/module.cpp" -w && cp "$here"/shadow/*.ymm shadow/ && (cd shadow && YMM_LIB_DESCRIBE="$w/shadow" "$ymm" ok_shadow.ymm > /dev/null 2>&1
		printf 'import Csv\ndefine function main(): { println(Csv.Origin()) }\n' > d.ymm && YMM_LIB_DESCRIBE="$w/shadow" "$ymm" d.ymm > /dev/null 2>&1
		want="$(tr -d "\r" < "$here/shadow/ok_shadow.expected")"
		[ "$("$ymm" --quiet ok_shadow.ymm 2>&1 </dev/null | tr -d "\r")" = "$want" ] || { echo "FAIL shadow: the VM did not take the library"; "$ymm" --quiet ok_shadow.ymm 2>&1 | head -5; exit 1; }
		$to "$ymm" -t ok_shadow.ymm > build.log 2>&1 && [ "$(./ok_shadow 2>&1 | tr -d "\r")" = "$want" ] || { echo "FAIL shadow: the native build did not take the library"; tail -5 build.log; exit 1; }
		"$ymm" --quiet bad_shadow.ymm 2>&1 | grep -q "parse" && ! "$ymm" --quiet bad_shadow.ymm > /dev/null 2>&1 || { echo "FAIL shadow: a function of the built-in module is still there"; exit 1; }) || fail=1
	# an outdated library is refused also when an up-to-date one was loaded before it (the stamp is a "unique" symbol on Linux: dlsym gives the first library's)
	if [ "$(uname -s)" = Linux ]; then
		mkdir stale && cp "${pre}kittest.$so" stale/ && (cd stale
			printf 'struct S { unsigned v[5]; };\nextern "C" { __attribute__((visibility("default"), used)) inline const S ylang_abi_stamp = {{1, 1, 1, 1, 1}}; void YlangLoadModule() { __builtin_trap(); } }\n' > stale.cpp
			${CXX:-g++} -std=c++17 -fPIC $shared stale.cpp -o "liby-stale.$so" || exit 1
			printf 'import KitTest\nimport Stale\n' > two.ymm; printf 'import Stale\n' > one.ymm
			for f in one two; do "$ymm" $f.ymm 2>&1 | grep -q "'Stale' .* was built for ABI 1 " || { echo "FAIL stale: $f.ymm did not refuse the outdated library"; exit 1; }; done
			# the same ABI number, other sizes (a library of another compiler): refused, and the help line says so
			printf 'struct S { unsigned v[6]; };\nextern "C" { __attribute__((visibility("default"), used)) inline const S ylang_abi_stamp = {{5, 1, 1, 1, 1, 1}}; void YlangLoadModule() { __builtin_trap(); } }\n' > other.cpp
			${CXX:-g++} -std=c++17 -fPIC $shared other.cpp -o "liby-other.$so" && printf 'import Other\n' > other.ymm && "$ymm" other.ymm 2>&1 | grep -q "other object sizes: the library was built by another compiler" || { echo "FAIL stale: a library with other object sizes was not refused with its cause"; exit 1; }) || fail=1
	fi
	# a library is found in $YENV_HOME/lib too (yenv's second installs), not only in ~/.yenv/lib
	mkdir -p yh/lib/ymm yhp && yhome="$w/yh" && cp "${pre}kittest.$so" yh/lib/ && printf 'define function twice(x): { return x * 2 }\n' > yh/lib/ymm/twicer.ymm && (cd yhp
		printf 'import KitTest\nimport "twicer.ymm"\ndefine function main(): { println(twicer.twice(21)) }\n' > yh.ymm
		[ "$(YENV_HOME="$yhome" "$ymm" --quiet yh.ymm 2>/dev/null </dev/null | tr -d "\r")" = 42 ] || { echo "FAIL yenv_home: a library in \$YENV_HOME/lib is not found"; exit 1; }
		$to "$ymm" -t yh.ymm > yh.build.log 2>&1 && [ "$(YENV_HOME="$yhome" ./yh 2>/dev/null </dev/null | tr -d "\r")" = 42 ] || { echo "FAIL yenv_home: a native program does not find a library in \$YENV_HOME/lib"; tail -3 yh.build.log; exit 1; }
		# a program handed on with its libraries in one folder: they are found next to it, whatever the current folder is
		mkdir ship && printf 'import KitTest\ndefine function main(): { println(42) }\n' > sh.ymm && YENV_HOME="$yhome" $to "$ymm" -t sh.ymm > sh.build.log 2>&1 && mv sh ship/ 2>/dev/null || mv sh.exe ship/ || { echo "FAIL ship: build"; exit 1; }
		YENV_HOME="$PWD/none" ship/sh >/dev/null 2>&1 </dev/null && { echo "FAIL ship: runs without its library"; exit 1; }
		cp "$yhome/lib/${pre}kittest.$so" ship/ && [ "$(YENV_HOME="$PWD/none" ship/sh 2>/dev/null </dev/null | tr -d "\r")" = 42 ] || { echo "FAIL ship: a native program does not find the library next to it"; exit 1; }
		HOME="$PWD" "$ymm" --quiet yh.ymm >/dev/null 2>&1 </dev/null && { echo "FAIL yenv_home: found without YENV_HOME"; exit 1; }; exit 0) || return 1
	# Windows: a DLL that another DLL next to it needs is found there, whatever the folder of the program; without that DLL the reason is named
	if [ $win = 1 ] && command -v cl > /dev/null; then
		mkdir dep yh2 && printf 'extern "C" __declspec(dllexport) int dep_value() { return 7; }\n' > dep/dep.cpp && printf '#include "ymmlib.hpp"\nusing namespace ymmlib;\nextern "C" __declspec(dllimport) int dep_value();\nextern "C" void YlangLoadModule(std::shared_ptr<Env> env, const std::vector<std::string> &symbols) {\n\tModule m(env, symbols, "Deplib", "needs another DLL");\n\tm.fn("Seven", {}, "int", "From dep.dll.", [](Args &) { return Value::Int(dep_value()); });\n\tm.finish();\n}\n' > dep/deplib.cpp && (cd dep \
			&& cl -nologo -LD -EHsc -w dep.cpp -Fe:dep.dll > dep.log 2>&1 && mk "$w/dep/y-deplib.dll" "$w/dep/deplib.cpp" dep.lib \
			&& printf 'import Deplib\ndefine function main(): { println(Deplib.Seven()) }\n' > ../dep.ymm && mkdir -p ../yh2/lib ../yh3/lib && cp dep.dll y-deplib.dll ../yh3/lib/ && cp y-deplib.dll ../yh2/lib/) || { echo "FAIL dep: building the DLLs"; fail=1; }
		[ "$(YENV_HOME="$w/yh3" "$ymm" --quiet dep.ymm 2>&1 </dev/null | tr -d "\r")" = 7 ] || { echo "FAIL dep: a DLL next to the library is not found"; fail=1; }
		YENV_HOME="$w/yh2" "$ymm" --quiet dep.ymm 2>&1 </dev/null | grep -q "exists but cannot be loaded" || { echo "FAIL dep: the reason a DLL does not load is not named"; YENV_HOME="$w/yh2" "$ymm" --quiet dep.ymm 2>&1 | head -5; fail=1; }
	fi
	[ $fail = 0 ] && echo "strict library tests ($lane): $n programs pass (checker, vm, native)"
	return $fail
}
# the host table has no hole: what inline code of the headers needs from ymm is in the table (an unresolved name here would be LNK2019 on Windows)
if [ $table = 1 ]; then
	hw="$(mktemp -d)"; ws+=("$hw")
	${CXX:-g++} -std=c++17 -O0 -fPIC -shared -Wl,-z,defs -DYLANG_HOST_TABLE -fkeep-inline-functions -w -isystem "$root/include" -isystem "$root/include/ylang" -isystem "$root/src" -I"$here/kittest" "$here/hosttable.cpp" -o "$hw/hosttable.so" 2> "$hw/log" || { echo "FAIL host table: a name of ymm is needed by a header and not in the table (library_host.hpp):"; grep -o "undefined reference to .*" "$hw/log" | sort -u | head -20; rc=1; }
	# a library built for a longer table than ymm's: it says so and the output printed before is not lost, also when stdout is a pipe
	cp -r "$root/include" "$hw/inc" && sed -i 's|^\tvoid (\*concThreadName)(std::string &);|&\n\tvoid (*futureMember)();|' "$hw/inc/ylang/library_host.hpp" && grep -q futureMember "$hw/inc/ylang/library_host.hpp" \
		&& ${CXX:-g++} -std=c++17 -O1 -fPIC -shared -DYLANG_LIBRARY -DYLANG_HOST_TABLE -w -isystem "$hw/inc" -isystem "$hw/inc/ylang" -isystem "$root/src" -I"$here/kittest" "$here/kittest/module.cpp" -o "$hw/liby-kittest.so" \
		&& mkdir "$hw/run" && cp "$hw/liby-kittest.so" "$hw/run/" && printf 'define function main(): {\n   println("before")\n   import KitTest\n   println(KitTest.Add(1, 2))\n}\n' > "$hw/run/new.ymm" \
		&& got="$(cd "$hw/run" && "$ymm" --quiet new.ymm 2>&1 | cat)" && [ "$got" = "$(printf 'before\nerror: a y-- library was built for a newer ymm than this one: run `yenv update`')" ] || { echo "FAIL host table: a library for a longer table: the output of the program is lost or the message is not given"; printf "%s\n" "${got:-}"; rc=1; }
fi
lane default || rc=1
if [ $table = 1 ]; then lane host-table "-DYLANG_LIBRARY -DYLANG_HOST_TABLE" || rc=1; fi
exit ${rc:-0}
