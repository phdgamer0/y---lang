#!/usr/bin/env python3
"""Line-based delta reduction of a y-- program.

usage: reduce.py prog.ymm out.ymm -- CMD...
CMD is run with the candidate file's path appended; exit status 0 means "still shows the problem".
Removes chunks of lines (halving the chunk size) while CMD stays 0. Blocks whose braces no longer balance
simply fail in CMD (a compile error is not the problem looked for), so no parser is needed.
Typical CMD: scripts/hunt/differs.sh (VM and native output differ, both ran).
"""
import os, subprocess, sys

src, out = sys.argv[1], sys.argv[2]
cmd = sys.argv[sys.argv.index("--") + 1:]
lines = open(src, encoding="utf-8").read().split("\n")
tmp = out + ".cand.ymm"


def bad(ls):
    open(tmp, "w", encoding="utf-8").write("\n".join(ls) + "\n")
    try:
        return subprocess.run(cmd + [tmp], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=120).returncode == 0
    except subprocess.TimeoutExpired:
        return False


if not bad(lines):
    sys.exit("the problem does not show on the input")
n = max(1, len(lines) // 2)
while True:
    i, changed = 0, False
    while i < len(lines):
        cand = lines[:i] + lines[i + n:]
        if cand and bad(cand):
            lines, changed = cand, True
        else:
            i += n
    if n == 1 and not changed:
        break
    n = max(1, n // 2) if not changed or n > 1 else 1
open(out, "w", encoding="utf-8").write("\n".join(lines) + "\n")
os.remove(tmp)
print(len(lines), "lines left in", out)
