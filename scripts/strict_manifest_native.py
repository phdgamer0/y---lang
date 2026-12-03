#!/usr/bin/env python3
"""Refresh the native flag and reason of the `strict` rows of strict_examples/MANIFEST.tsv (stage S15).

For every strict row the strict file is verified like scripts/strict_examples_check.py does (checker, same output as the original on the VM) and the
native flag / reason of `ymm --emit-cpp --strict-report` is written back. A row that no longer passes the checker or prints something else is listed
(and left as it is). usage: scripts/strict_manifest_native.py [-j N] [--ymm PATH] [--dry]
"""
import argparse, concurrent.futures as cf, os, sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import strict_examples_check as C


def one(args):
    ymm, row = args
    rel, status, nat, reason = row
    if status != "strict":
        return row, row, None
    sf = C.strict_path(rel)
    try:
        r = C.verify(ymm, rel, sf)
    except Exception as ex:
        return row, row, "verify crashed: %s" % ex
    if r["checker"]:
        return row, row, "checker: " + r["checker"]
    if not r["same"]:
        return row, row, "output differs from the original"
    return row, [rel, status, r["nat"], r["nreason"] if r["nat"] == "no" else ""], None


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("-j", type=int, default=4)
    ap.add_argument("--ymm", default=os.path.join(C.REPO, "build", "release", "ymm"))
    ap.add_argument("--dry", action="store_true")
    a = ap.parse_args()
    ymm = os.path.abspath(a.ymm)
    rows = C.read_manifest()
    new, bad = [], []
    with cf.ThreadPoolExecutor(min(a.j, 4)) as ex:
        for old, nw, err in ex.map(one, [(ymm, r) for r in rows]):
            new.append(nw)
            if err:
                bad.append((old[0], err))
    for p, e in bad:
        print("PROBLEM", p, "|", e)
    changed = sum(1 for o, n in zip(rows, new) if o != n)
    yes = sum(1 for r in new if r[1] == "strict" and r[2] == "yes")
    print("rows %d, changed %d, strict %d, native yes %d, problems %d" % (len(rows), changed, sum(1 for r in new if r[1] == "strict"), yes, len(bad)))
    if not a.dry:
        path = os.path.join(C.SE, "MANIFEST.tsv")
        with open(path, encoding="utf-8") as f:
            header = f.readline()
        with open(path, "w", encoding="utf-8") as f:
            f.write(header)
            for r in new:
                f.write("\t".join(r) + "\n")


if __name__ == "__main__":
    main()
