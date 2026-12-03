#!/usr/bin/env python3
"""Histograms over strict_examples/MANIFEST.tsv: native refusal reasons, checker errors of the `failed` programs, other statuses.
usage: scripts/strict_examples_hist.py"""
import collections, os, re, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import strict_examples_check as C

def norm(r):
    r = re.sub(r" at \d+:\d+", " at L:C", r)
    r = re.sub(r"'[^']*'", "X", r)
    r = re.sub(r"\d+", "N", r)
    return r[:110]

def show(title, c, n=25):
    print("\n" + title)
    for k, v in c.most_common(n):
        print("%6d  %s" % (v, k))

rows = C.read_manifest()
nat = collections.Counter(norm(r[3]) for r in rows if r[1] == "strict" and r[2] == "no")
show("strict-native: no, by first refusal reason (%d programs)" % sum(nat.values()), nat, 30)
fail = collections.Counter(norm(re.sub(r" \[the traced.*", "", r[3])) for r in rows if r[1] == "failed")
show("failed, by first checker error (%d programs)" % sum(fail.values()), fail, 40)
for st in ("dynamic-by-purpose", "library", "skip"):
    c = collections.Counter(norm(re.sub(r"\(the original[^)]*\)|\[after[^]]*\]", "", r[3])) for r in rows if r[1] == st)
    show("%s (%d programs)" % (st, sum(c.values())), c, 12)
