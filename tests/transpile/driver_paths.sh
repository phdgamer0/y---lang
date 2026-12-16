#!/bin/bash
# usage (repo root): bash tests/transpile/driver_paths.sh build/release/ymm [build_cmake]
# `ymm -t` must never run a file name as a shell command, must honour -o, and must say clearly when the output is not writable.
# Runs in the source-tree mode and, when the CMake build dir is given, in the installed layout (cmake --install into a temp dir).
Y=$(readlink -f "$1")
B=${2:+$(readlink -f "$2")}
D=$(mktemp -d)
trap 'chmod -R u+w "$D"; rm -rf "$D"' EXIT
fail=0
# Windows (MSYS2): file names with a quote or a newline cannot exist, and chmod a-w does not make a directory read-only
win=0; case "$(uname -s)" in MINGW*|MSYS*|CYGWIN*) win=1 ;; esac
check() { if [ "$2" != "$3" ]; then echo "FAIL $1: got '$2' expected '$3'"; fail=1; fi; }
modes=("$Y")
if [ -n "$B" ]; then cmake --install "$B" --prefix "$D/inst" >/dev/null 2>&1 && modes+=("$D/inst/bin/ymm"); fi
n=0
for ymm in "${modes[@]}"; do
	n=$((n+1)); W="$D/w$n"; mkdir -p "$W"; cd "$W" || exit 1
	for name in '$(touch PWNED).ymm' '`touch PWNED`.ymm' 'a;touch PWNED;.ymm' 'q"uo te.ymm' "sq'uote.ymm" 'new
line.ymm' 'sp ace $x.ymm'; do
		if [ $win = 1 ]; then case "$name" in *'"'*|*$'\n'*) continue ;; esac; fi
		echo 'define function main(): { println("hi") }' > "$name"
		"$ymm" -t "$name" >/dev/null 2>&1
		check "[$n] built '$name'" "$(./"${name%.ymm}" 2>&1)" "hi"
	done
	check "[$n] injection" "$(ls PWNED 2>&1 | head -c 4)" "ls: "
	"$ymm" -t 'sp ace $x.ymm' -o "$W/out bin" >/dev/null 2>&1
	check "[$n] -o" "$("$W/out bin" 2>&1)" "hi"
	# a method called `bytes` (a library object has one) is not the packed bytes type: `ymm -t` must not refuse it
	printf 'define class Body: {\n   #public:\n      define function bytes(): { return [5, 7] }\n      define function read_bytes(): { return [1] }\n   #protected:\n   #private:\n}\ndefine function main(): { let b = Body()\n println(b.bytes()[0] + b.read_bytes()[0]) }\n' > mb.ymm
	"$ymm" -t mb.ymm >/dev/null 2>&1
	check "[$n] .bytes() method" "$(./mb 2>&1)" "6"
	# a strict program the strict native backend refuses: its reason is reported once, at its own position, not once per fixed-width type mention
	printf '#mode=strict\ndefine class K: {\n   #public:\n      define function __to_int__() -> int: { return 1 }\n   #private:\n   #protected:\n}\ndefine function main() -> None: {\n   let a: uint8 = 1\n   let b: uint16 = 2\n   println(uint16(a) + b, int(K()))\n}\n' > sr.ymm
	msg=$("$ymm" -t sr.ymm 2>&1)
	check "[$n] strict refusal once" "$(echo "$msg" | grep -c '^error\[unsupported\]')" "1"
	case "$msg" in *"strict native backend refuses it: magic method __to_int__"*) ;; *) echo "FAIL [$n] strict refusal text: $msg"; fail=1;; esac
	case "$msg" in *"old backend has no"*) echo "FAIL [$n] strict refusal mentions the old backend: $msg"; fail=1;; esac
	# read-only source directory: a clear error, not an internal one
	mkdir ro; echo 'define function main(): { println("hi") }' > ro/p.ymm; chmod a-w ro
	if [ "$(id -u)" != 0 ] && [ $win = 0 ]; then
		msg=$("$ymm" -t ro/p.ymm 2>&1); rc=$?
		check "[$n] ro rc" "$rc" 1
		case "$msg" in *"Internal C++ Error"*) echo "FAIL [$n] ro: internal error"; fail=1;; esac
		case "$msg" in *"cannot write"*) ;; *) echo "FAIL [$n] ro: no clear message: $msg"; fail=1;; esac
		"$ymm" -t ro/p.ymm -o "$W/viaO" >/dev/null 2>&1
		check "[$n] ro with -o" "$("$W/viaO" 2>&1)" "hi"
	fi
	chmod u+w ro
done
# three runs at once give three right executables (source-tree mode shares one build target)
mkdir "$D/par"
for k in 1 2 3; do echo "define function main(): { println(\"prog $k\") }" > "$D/par/cc$k.ymm"; done
for k in 1 2 3; do ("$Y" -t "$D/par/cc$k.ymm" >/dev/null 2>&1) & done
wait
for k in 1 2 3; do check "parallel $k" "$("$D/par/cc$k" 2>&1)" "prog $k"; done
[ $fail = 0 ] && echo "driver paths: ok"
exit $fail
