#!/usr/bin/env bash
# Tests of `ymm strictify` (tools/strictify/strictify.ymm).
# usage: tests/strictify/run.sh <ymm>            compare with the .expected files
#        tests/strictify/run.sh <ymm> --update   rewrite the .expected files from the current output
# Each case in cases/ is converted; the result must equal cases/NAME.expected, pass `ymm -c`, and (unless the case is listed in
# cases/KNOWN_RED) print what the dynamic original prints. cases/KNOWN_RED lists the cases that are meant to stay red: their exit status
# must be 1 and their output has the `~ strictify: review:` marks.
set -u
YMM=$(cd "$(dirname "${1:?usage: run.sh <ymm> [--update]}")" && pwd)/$(basename "$1")
UPDATE=${2:-}
HERE=$(cd "$(dirname "$0")" && pwd)
T=$(mktemp -d "${TMPDIR:-/tmp}/strictify_test.XXXXXX")
trap 'rm -rf "$T"' EXIT
fail=0
total=0
norm() { grep -v '^Program finished successfully'; }
for src in "$HERE"/cases/*.ymm; do
   name=$(basename "$src" .ymm)
   total=$((total + 1))
   mkdir -p "$T/$name"
   cp "$src" "$T/$name/$name.ymm"
   red=0
   grep -qx "$name" "$HERE/cases/KNOWN_RED" 2>/dev/null && red=1
   (cd "$T/$name" && "$YMM" strictify --quiet "$name.ymm" -o out.ymm </dev/null >/dev/null 2>err.txt)
   rc=$?
   if [ $red = 1 ] && [ $rc != 1 ]; then echo "FAIL $name: exit status $rc, expected 1"; fail=$((fail + 1)); continue; fi
   if [ $red = 0 ] && [ $rc != 0 ]; then echo "FAIL $name: exit status $rc, expected 0"; sed 's/^/   /' "$T/$name/err.txt" | head -5; fail=$((fail + 1)); continue; fi
   if [ "$UPDATE" = "--update" ]; then cp "$T/$name/out.ymm" "$HERE/cases/$name.expected"; fi
   if ! diff -u "$HERE/cases/$name.expected" "$T/$name/out.ymm" >"$T/$name/diff.txt"; then
      echo "FAIL $name: result differs from $name.expected"; head -20 "$T/$name/diff.txt"; fail=$((fail + 1)); continue
   fi
   if [ $red = 0 ]; then
      if ! (cd "$T/$name" && "$YMM" -c out.ymm >/dev/null 2>chk.txt </dev/null); then echo "FAIL $name: the result does not pass the checker"; head -5 "$T/$name/chk.txt"; fail=$((fail + 1)); continue; fi
      # warnings differ (the strict file has other lints): compare the program's standard output only
      a=$(cd "$T/$name" && "$YMM" "$name.ymm" </dev/null 2>/dev/null | norm)
      b=$(cd "$T/$name" && "$YMM" out.ymm </dev/null 2>/dev/null | norm)
      if [ "$a" != "$b" ]; then echo "FAIL $name: the result prints something else than the original"; fail=$((fail + 1)); continue; fi
   fi
done
# options: --check writes nothing, --in-place keeps a backup, -h prints the usage
mkdir -p "$T/opts"
cp "$HERE/cases/basic.ymm" "$T/opts/p.ymm"
(cd "$T/opts" && "$YMM" strictify --check --quiet p.ymm >/dev/null 2>&1) || { echo "FAIL --check: exit status"; fail=$((fail + 1)); }
cmp -s "$HERE/cases/basic.ymm" "$T/opts/p.ymm" || { echo "FAIL --check changed the file"; fail=$((fail + 1)); }
(cd "$T/opts" && "$YMM" strictify --in-place --quiet p.ymm >/dev/null 2>&1) || { echo "FAIL --in-place: exit status"; fail=$((fail + 1)); }
cmp -s "$HERE/cases/basic.ymm" "$T/opts/p.ymm.bak" || { echo "FAIL --in-place: no backup"; fail=$((fail + 1)); }
head -1 "$T/opts/p.ymm" | grep -qx '#mode=strict' || { echo "FAIL --in-place: no pragma"; fail=$((fail + 1)); }
(cd "$T/opts" && "$YMM" strictify --in-place --quiet p.ymm >/dev/null 2>&1) || { echo "FAIL --in-place twice: exit status"; fail=$((fail + 1)); }
cmp -s "$HERE/cases/basic.ymm" "$T/opts/p.ymm.bak" || { echo "FAIL --in-place twice: the second run replaced the backup of the original"; fail=$((fail + 1)); }
(cd "$T/opts" && "$YMM" strictify -h 2>&1 | grep -q '^usage: ymm strictify') || { echo "FAIL -h"; fail=$((fail + 1)); }
(cd "$T/opts" && "$YMM" strictify --bogus p.ymm >/dev/null 2>&1); [ $? = 2 ] || { echo "FAIL unknown option: exit status"; fail=$((fail + 1)); }
# a top-level `main()` call is dropped (main is called by itself), and global flags may come before the subcommand
printf 'define function main(): {\n  println("hi")\n}\nmain()\n' > "$T/opts/mc.ymm"
(cd "$T/opts" && "$YMM" --quiet strictify mc.ymm -o mc_out.ymm >/dev/null 2>&1) || { echo "FAIL main() call: exit status (or global flag before strictify)"; fail=$((fail + 1)); }
grep -q '^main()' "$T/opts/mc_out.ymm" && { echo "FAIL main() call was kept"; fail=$((fail + 1)); }
(cd "$T/opts" && "$YMM" -c mc_out.ymm >/dev/null 2>&1) || { echo "FAIL main() call: result does not compile"; fail=$((fail + 1)); }
# D184: a global flag before the subcommand reaches the tool (`--quiet` silences it; an unknown one is its usage error, exit 2); params never changed are const
q=$(cd "$T/opts" && "$YMM" --quiet strictify mc.ymm -o mc_q.ymm 2>&1 >/dev/null)
[ -z "$q" ] || { echo "FAIL --quiet before strictify was dropped: $q"; fail=$((fail + 1)); }
(cd "$T/opts" && "$YMM" --bogus strictify mc.ymm -o mc_b.ymm >/dev/null 2>&1); [ $? = 2 ] || { echo "FAIL global flag before strictify was dropped (unknown flag accepted)"; fail=$((fail + 1)); }
printf 'define function add(a, b): {\n  return a + b\n}\ndefine function main(): {\n  print(add(1, 2))\n}\n' > "$T/opts/cp.ymm"
(cd "$T/opts" && "$YMM" strictify --quiet cp.ymm -o cp_out.ymm >/dev/null 2>&1)
grep -q 'add(const a: int, const b: int)' "$T/opts/cp_out.ymm" || { echo "FAIL strictify did not mark unchanged parameters const"; fail=$((fail + 1)); }
(cd "$T/opts" && "$YMM" -c cp_out.ymm 2>&1 | grep -q W0044) && { echo "FAIL strictify output has W0044"; fail=$((fail + 1)); }
total=$((total + 11))
echo "strictify: $((total - fail)) of $total passed"
[ $fail = 0 ]
