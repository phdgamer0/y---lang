#!/usr/bin/env python3
"""Print the programs of a transpile_check.py --json file that are not a clean pass.

usage: show.py results.json
A `pass` with a reason (same compile-time error in VM and native) is listed too: such a probe ran nothing.
"""
import collections, json, os, sys

data = json.load(open(sys.argv[1]))
recs = data["programs"] if isinstance(data, dict) and "programs" in data else data
if isinstance(recs, dict):
    recs = list(recs.values())
count = collections.Counter()
for r in recs:
    c = r.get("class")
    count[c if not (c == "pass" and r.get("reason")) else "pass(no run)"] += 1
    if c == "pass" and not r.get("reason"):
        continue
    print("%-13s %s | %s | %s" % (c, os.path.basename(r["path"]), r.get("reason", "")[:150], str(r.get("detail", ""))[:260]))
print(dict(count))
