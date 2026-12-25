#!/usr/bin/env python3
"""Native against the VM over every `strict-native: yes` program of strict_examples/MANIFEST.tsv (stage S15, what S14 did by hand).

Stages the original folders (BOOK_EXAMPLES, `example programs/`) into DIR, lays every strict file over its original (so strict modules replace the
imports), then runs scripts/transpile_check.py --native over the native programs only.
usage: scripts/strict_native_all.py DIR [-j N] [--ymm PATH] [--only SUBSTRING]
"""
import argparse, os, shutil, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import strict_examples_check as C


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("dir")
    ap.add_argument("-j", type=int, default=3)
    ap.add_argument("--ymm", default=os.path.join(C.REPO, "build", "release", "ymm"))
    ap.add_argument("--only", default="")
    a = ap.parse_args()
    root = os.path.abspath(a.dir)
    shutil.rmtree(root, ignore_errors=True)
    rows = [r for r in C.read_manifest() if r[1] == "strict" and r[2] == "yes" and a.only in r[0]]
    staged = set()
    files = []
    for rel, *_ in rows:
        sp = C.src_path(rel)
        sdir = os.path.dirname(sp)
        top = rel.split("/")[1] if rel.startswith("book/") else "A"
        dst_top = os.path.join(root, top)
        if top not in staged:
            C.stage(os.path.join(C.BOOK, top) if top != "A" else C.SRC_A, dst_top)
            staged.add(top)
        sub = os.path.relpath(sp, os.path.join(C.BOOK, top) if top != "A" else C.SRC_A)
        out = os.path.join(dst_top, sub)
        shutil.copyfile(C.strict_path(rel), out)
        files.append(out)
    # strict modules the programs import: the strict version of every strict row goes over its original
    for rel, st, *_ in C.read_manifest():
        if st != "strict":
            continue
        top = rel.split("/")[1] if rel.startswith("book/") else "A"
        if top in staged:
            sub = os.path.relpath(C.src_path(rel), os.path.join(C.BOOK, top) if top != "A" else C.SRC_A)
            dst = os.path.join(root, top, sub)
            if os.path.exists(os.path.dirname(dst)):
                shutil.copyfile(C.strict_path(rel), dst)
    lst = os.path.join(root, "native_list.txt")
    with open(lst, "w") as f:
        f.write("\n".join(files) + "\n")
    print("staged %d native programs in %s" % (len(files), root), file=sys.stderr)
    cmd = [sys.executable, os.path.join(HERE, "transpile_check.py"), "--ymm", a.ymm, "-j", str(a.j), "--native", "--fail", "--scratch", os.path.join(root, "_scratch")] + files
    sys.exit(subprocess.call(cmd))


if __name__ == "__main__":
    main()
