#!/usr/bin/env python3
"""Mechanical start of a move to `#mode=strict`: adds the pragma and rewrites `let x = v` to `let x := v`.
It invents no types: parameters and return types stay as they are. With --check it only reports how many
programs of the folders pass the S1 checks after the rewrite and which errors are the commonest.

usage: scripts/to_strict.py [--ymm build/release/ymm] --check DIR_OR_FILE...      (report)
       scripts/to_strict.py FILE.ymm [-o OUT.ymm]                                 (convert one file)
"""
import argparse, collections, os, re, subprocess, sys, tempfile

LET = re.compile(r"^(\s*let\s+(?:const\s+)?[A-Za-z_][\w.]*)\s*=(?![=>])", re.M)

def convert(text):
    text = LET.sub(r"\1 :=", text)
    lines = text.split("\n")
    at = 1 if lines and lines[0].startswith("#!") else 0
    lines.insert(at, "#mode=strict")
    return "\n".join(lines)

def files(paths):
    for p in paths:
        if os.path.isdir(p):
            for root, _, names in os.walk(p):
                for n in sorted(names):
                    if n.endswith(".ymm"):
                        yield os.path.join(root, n)
        else:
            yield p

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("paths", nargs="+")
    ap.add_argument("--ymm", default=os.path.join(os.path.dirname(__file__), "..", "build", "release", "ymm"))
    ap.add_argument("--check", action="store_true")
    ap.add_argument("-o")
    a = ap.parse_args()
    if not a.check:
        src = open(a.paths[0], encoding="utf-8").read()
        (open(a.o, "w", encoding="utf-8") if a.o else sys.stdout).write(convert(src))
        return
    total, passed, kinds, first = 0, 0, collections.Counter(), collections.Counter()
    with tempfile.TemporaryDirectory() as d:
        for f in files(a.paths):
            try:
                src = open(f, encoding="utf-8").read()
            except UnicodeDecodeError:
                continue
            tmp = os.path.join(d, "t.ymm")
            open(tmp, "w", encoding="utf-8").write(convert(src))
            r = subprocess.run([os.path.abspath(a.ymm), "-c", "t.ymm"], cwd=d, capture_output=True, text=True, timeout=60)
            total += 1
            errs = re.findall(r"^error\[(S\d+ [\w-]+)\]", r.stderr, re.M)
            other = r.returncode != 0 and not errs
            if r.returncode == 0:
                passed += 1
            for e in errs:
                kinds[e] += 1
            if errs:
                first[errs[0]] += 1
            if other:
                kinds["(other error: syntax or compile)"] += 1
    print(f"{passed} of {total} programs pass the S1 checks after the rewrite")
    print("errors by kind (all errors, all files):")
    for k, n in kinds.most_common():
        print(f"  {n:6d}  {k}")
    print("first error of each failing file:")
    for k, n in first.most_common():
        print(f"  {n:6d}  {k}")

main()
