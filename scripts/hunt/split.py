#!/usr/bin/env python3
"""Split a bundle of probe programs into files.

usage: split.py BUNDLE OUTDIR
A bundle is text; a line `=== name.ymm` starts a program that runs to the next such line.
"""
import os, sys

bundle, out = sys.argv[1], sys.argv[2]
os.makedirs(out, exist_ok=True)
name, buf, n = None, [], 0
for line in open(bundle, encoding="utf-8").read().split("\n") + ["=== "]:
    if line.startswith("=== "):
        if name:
            open(os.path.join(out, name), "w", encoding="utf-8").write("\n".join(buf).rstrip("\n") + "\n")
            n += 1
        name, buf = line[4:].strip(), []
    else:
        buf.append(line)
print(n, "programs written to", out)
