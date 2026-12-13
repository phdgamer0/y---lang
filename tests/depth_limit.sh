#!/usr/bin/env bash
# Ruling 4 (2026-12-03): the call depth limit is settable. Checks `--max-depth`, ymm.json "max_call_depth" and YMM_MAX_DEPTH
# on the VM, the .ymc, the old native backend and the strict native backend (the last two only with NATIVE=1: they build).
# usage: tests/depth_limit.sh [path/to/ymm]
set -u
here="$(cd "$(dirname "$0")" && pwd)"
ymm="${1:-$here/../build/release/ymm}"
work="$(mktemp -d)"; trap 'rm -rf "$work"' EXIT
cd "$work"
cat > dp.ymm <<'EOF'
define function f(const n: int) -> int: { if n == 0: { return 0 } return 1 + f(n - 1) }
define function main(): {
   try: { println(f(30000)) } catch RecursionError as e do: { println(e.message) }
   try: { println(f(150)) } catch RecursionError as e do: { println(e.message) }
}
EOF
cat > st.ymm <<'EOF'
#mode=strict
define function f(const n: int) -> int: { if n == 0: { return 0 } return 1 + f(n - 1) }
define function main() -> None: {
   try: { println(f(30000)) } catch RecursionError as e do: { println(e.message) }
   try: { println(f(150)) } catch RecursionError as e do: { println(e.message) }
}
EOF
fail=0
to=""; command -v timeout >/dev/null && to="timeout 60" # macOS has no timeout by default
run() { $to "$@" 2>/dev/null | grep -v '^Program'; }
check() { # name expected actual
	if [ "$2" != "$3" ]; then echo "FAIL $1"; echo "  want: $2"; echo "  got:  $3"; fail=$((fail + 1)); else echo "ok   $1"; fi
}
D="Maximum recursion depth exceeded (20000 nested calls). Check the base case of the recursive function."
S="Maximum recursion depth exceeded (100 nested calls). Check the base case of the recursive function."
check default "$(printf '%s\n150' "$D")" "$(run "$ymm" dp.ymm)"
check flag-big "$(printf '30000\n150')" "$(run "$ymm" --max-depth 100000 dp.ymm)"
check flag-small "$(printf '%s\n%s' "$S" "$S")" "$(run "$ymm" --max-depth 100 dp.ymm)"
check env "$(printf '30000\n150')" "$(YMM_MAX_DEPTH=50000 run "$ymm" dp.ymm)"
mkdir proj
cp dp.ymm proj/
echo '{"project": {"name": "p", "entry_point": "dp.ymm"}, "runtime_options": {"max_call_depth": 100}}' > proj/ymm.json
check manifest "$(printf '%s\n%s' "$S" "$S")" "$(run "$ymm" proj/dp.ymm)"
check flag-beats-manifest "$(printf '30000\n150')" "$(run "$ymm" --max-depth 100000 proj/dp.ymm)"
"$ymm" -c dp.ymm >/dev/null 2>&1
check ymc-flag "$(printf '30000\n150')" "$(run "$ymm" --max-depth 100000 dp.ymc)"
check bad-flag "FATAL ERROR: --max-depth needs a whole number from 100 to 5000000" "$("$ymm" --max-depth 5 dp.ymm 2>&1)"
if [ "${NATIVE:-0}" = 1 ]; then
	for f in dp st; do
		cp $f.ymm n$f.ymm
		${to:+timeout 600} "$ymm" -t n$f.ymm >/dev/null 2>&1
		check native-$f-default "$(printf '%s\n150' "$D")" "$(run ./n$f)"
		check native-$f-env "$(printf '%s\n%s' "$S" "$S")" "$(YMM_MAX_DEPTH=100 run ./n$f)"
		check native-$f-env-big "$(printf '30000\n150')" "$(YMM_MAX_DEPTH=100000 run ./n$f)"
	done
fi
echo "depth_limit: $fail failed"
exit $fail
