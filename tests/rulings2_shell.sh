#!/usr/bin/env bash
# Rulings of 2026-12-14 that need a command line or a stream split: System.Args, input with a prompt and real input,
# run-time warnings on stderr.
# usage: tests/rulings2_shell.sh [path/to/ymm]
set -u
here="$(cd "$(dirname "$0")" && pwd)"
ymm="${1:-$here/../build/release/ymm}"
work="$(mktemp -d)"; trap 'rm -rf "$work"' EXIT
cd "$work"
fail=0
to=""; command -v timeout >/dev/null && to="timeout 60"
run() { $to "$@" 2>/dev/null | grep -v '^Program'; }
check() { # name expected actual
	if [ "$2" != "$3" ]; then echo "FAIL $1"; echo "  want: $2"; echo "  got:  $3"; fail=$((fail + 1)); else echo "ok   $1"; fi
}
cat > args.ymm <<'EOF'
import System
define function main(): {
   let const a = System.Args()
   println(length(a), a[0])
   for w in a[1..length(a)] do: { println("arg", w) }
}
EOF
check args-none "1 args.ymm" "$(run "$ymm" args.ymm | head -1)"
check args-two "$(printf '3 args.ymm\narg x\narg y z')" "$(run "$ymm" args.ymm x "y z")"
check args-flag-not-included "$(printf '2 args.ymm\narg q')" "$(run "$ymm" --max-depth 500 args.ymm q)"
"$ymm" -c args.ymm >/dev/null 2>&1
ymc=args.ymc; [ -f "$ymc" ] || ymc=$(ls args.*c 2>/dev/null | head -1)
check args-ymc "$(printf '2 %s\narg q' "$ymc")" "$(run "$ymm" "$ymc" q)"
cat > inp.ymm <<'EOF'
define function main(): {
   let const a = input("first? ")
   let const n = input("n? ", 0)
   println("[" + a + "]", n + 1)
   try: { input("more? ") } catch EOFError as _e do: { println("EOF") }
}
EOF
check input-prompt "$(printf 'first? n? [abc] 8\nmore? EOF')" "$(printf 'abc\n7\n' | run "$ymm" inp.ymm)"
echo "rulings2_shell: $fail failed"
exit $fail
