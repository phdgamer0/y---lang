#!/usr/bin/env python3
"""Promote hand-written strict versions: verify each (checker, same output as the original, native flag) and set its MANIFEST.tsv row to `strict`.
usage: scripts/strict_promote.py [--ymm PATH] REL...   (REL = manifest path; the strict file is already in place and listed in HAND.txt)"""
import argparse, os, sys
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import strict_examples_check as C

ap = argparse.ArgumentParser()
ap.add_argument("--ymm", default=os.path.join(C.REPO, "build", "release", "ymm"))
ap.add_argument("rels", nargs="+")
a = ap.parse_args()
mf = os.path.join(C.SE, "MANIFEST.tsv")
lines = open(mf, encoding="utf-8").read().split("\n")
for rel in a.rels:
    r = C.verify(os.path.abspath(a.ymm), rel, C.strict_path(rel))
    if r["checker"] or not r["same"]:
        print("NOT OK", rel, r["checker"] or "output differs")
        continue
    for i, l in enumerate(lines):
        if l.split("\t")[0] == rel:
            lines[i] = "\t".join([rel, "strict", r["nat"], r["nreason"] if r["nat"] == "no" else ""])
            print("ok", rel, r["nat"])
open(mf, "w", encoding="utf-8").write("\n".join(lines))
