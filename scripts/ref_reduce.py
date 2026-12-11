#!/usr/bin/env python3
"""Reduce a program line by line (ddmin) while a shell test still succeeds.

usage: ref_reduce.py PROGRAM.ymm 'TEST {}' [-o reduced.ymm]
TEST is a shell command with {} for the candidate file; exit status 0 means "still shows the bug".
Example: ref_reduce.py f1.ymm 'timeout 5 build/release/ymm {} >/dev/null 2>&1; [ $? = 124 ]'
"""
import os, subprocess, sys, tempfile


def main():
    src, test = sys.argv[1], sys.argv[2]
    out = sys.argv[4] if len(sys.argv) > 4 and sys.argv[3] == "-o" else src + ".min.ymm"
    lines = open(src).read().split("\n")
    d = tempfile.mkdtemp()
    cand = os.path.join(d, "cand.ymm")

    def ok(ls):
        open(cand, "w").write("\n".join(ls))
        return subprocess.run(test.replace("{}", cand), shell=True, cwd=d, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL).returncode == 0

    if not ok(lines):
        print("the original does not pass the test")
        return 1
    n = 2
    while len(lines) >= 2:
        chunk = max(1, len(lines) // n)
        reduced = False
        i = 0
        while i < len(lines):
            trial = lines[:i] + lines[i + chunk:]
            if trial and ok(trial):
                lines = trial
                reduced = True
            else:
                i += chunk
        if not reduced:
            if chunk == 1:
                break
            n = min(len(lines), n * 2)
        else:
            n = max(n - 1, 2)
    open(out, "w").write("\n".join(lines))
    print("reduced to %d lines: %s" % (len(lines), out))
    return 0


if __name__ == "__main__":
    sys.exit(main())
