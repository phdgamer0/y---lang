#!/usr/bin/env python3
"""Corpus run of `ymm strictify` (tools/strictify/strictify.ymm).

For every strict_examples/MANIFEST.tsv row whose status is `strict` and that is not in HAND.txt (the rows to_strict.py converted without help):
run strictify over the original source in a private copy of its folder (the strict versions of the modules it imports laid over it, as
scripts/strict_examples_check.py does), then check that the result passes `ymm -c` and prints what the original prints (stdin /dev/null).
The committed strict version of the same row (made by to_strict.py) is the baseline: it passes by construction, so the baseline rate is 100%.
usage: tests/strictify/corpus.py [-j N] [--ymm PATH] [--only SUBSTR] [--sample N] [--seed S] [--list-fail] [--base]
  --base   also run scripts/to_strict.py on the same rows (slow) and report its fresh pass rate
"""
import argparse, collections, concurrent.futures as cf, os, random, re, shutil, subprocess, sys, tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, os.path.join(REPO, "scripts"))
import strict_examples_check as sec  # noqa: E402

TOOL = os.path.join(REPO, "tools", "strictify", "strictify.ymm")

def hand_rows():
    with open(os.path.join(sec.SE, "HAND.txt"), encoding="utf-8") as f:
        return {l.strip() for l in f if l.strip() and not l.startswith("#")}

def one(args):
    ymm, rel, base = args
    sp = sec.src_path(rel)
    if not os.path.isfile(sp):
        return rel, "missing", ""
    with tempfile.TemporaryDirectory(dir=os.environ.get("TMPDIR")) as t:
        a, b = os.path.join(t, "a"), os.path.join(t, "b")
        sec.stage(os.path.dirname(sp), a)
        sec.stage(os.path.dirname(sp), b)
        sec.overlay(sp, b)
        name = os.path.basename(sp)
        # the original: the dynamic source (the overlay replaced only its imports)
        shutil.copyfile(sp, os.path.join(b, name))
        o1 = sec.run(ymm, [name], a)
        if o1[2] == 124:
            return rel, "skip", "original timed out"
        out = os.path.join(b, "__strictified.ymm")
        if base:
            with sec.tc.SLOTS:
                r = subprocess.run([sys.executable, os.path.join(REPO, "scripts", "to_strict.py"), name, "--ymm", ymm, "-o", out], cwd=b,
                                   capture_output=True, text=True, timeout=240, stdin=subprocess.DEVNULL, errors="replace", env=sec.tc.in_slot())
        else:
            try:
                with sec.tc.SLOTS:
                    r = subprocess.run([ymm, TOOL, "--", "--ymm", ymm, "--quiet", "--keep-lines", name, "-o", out], cwd=b, capture_output=True, text=True,
                                       timeout=240, stdin=subprocess.DEVNULL, errors="replace", env=sec.tc.in_slot())
            except subprocess.TimeoutExpired:
                return rel, "tool timeout", ""
        if not os.path.exists(out):
            return rel, "tool crash", (r.stderr.strip().split("\n") or [""])[-1][:120]
        shutil.copyfile(out, os.path.join(b, name))     # the result under the original's name: a program may print its own file name
        c = sec.run(ymm, ["-c", name], b)
        if c[2] != 0:
            m = re.search(r"^error\[(\S+ \S+)\]", c[1], re.M)
            return rel, "checker", m.group(1) if m else c[1].strip().split("\n")[0][:80]
        o2 = sec.run(ymm, [name], b)
        if sec.norm(o1[0]) != sec.norm(o2[0]) or o1[2] != o2[2]:
            return rel, "output differs", ""
        return rel, "pass", ""

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("-j", type=int, default=2)
    ap.add_argument("--ymm", default=os.path.join(REPO, "build", "release", "ymm"))
    ap.add_argument("--only", default="")
    ap.add_argument("--sample", type=int, default=0)
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--list-fail", action="store_true")
    ap.add_argument("--base", action="store_true")
    ap.add_argument("--rows", help="only the rows listed in this file (one source path per line; lines `FAIL path | why` of a previous run work too)")
    a = ap.parse_args()
    ymm = os.path.abspath(a.ymm)
    hand = hand_rows()
    rows = [r[0] for r in sec.read_manifest() if r[1] == "strict" and r[0] not in hand and a.only in r[0]]
    if a.rows:
        want = set()
        for l in open(a.rows, encoding="utf-8"):
            l = l.strip()
            if l.startswith("FAIL "):
                l = l[5:].split(" | ")[0]
            want.add(l)
        rows = [r for r in rows if r in want]
    if a.sample and a.sample < len(rows):
        random.Random(a.seed).shuffle(rows)
        rows = sorted(rows[:a.sample])
    res = collections.Counter()
    why = collections.Counter()
    bad = []
    with cf.ThreadPoolExecutor(a.j) as ex:
        for rel, st, detail in ex.map(one, [(ymm, r, a.base) for r in rows]):
            res[st] += 1
            if st not in ("pass", "skip"):
                why[(st, detail)] += 1
                bad.append((rel, st, detail))
    n = sum(res.values()) - res["skip"]
    print("%s: %d rows, %d skipped (original times out), %d pass of %d = %.1f%%" % ("to_strict.py" if a.base else "strictify", len(rows), res["skip"], res["pass"], n, 100.0 * res["pass"] / max(n, 1)))
    for k, v in res.most_common():
        print("  %5d %s" % (v, k))
    print("most common causes:")
    for (st, d), v in why.most_common(15):
        print("  %5d %s %s" % (v, st, d))
    if a.list_fail:
        for rel, st, d in sorted(bad):
            print("FAIL", rel, "|", st, d)

if __name__ == "__main__":
    main()
