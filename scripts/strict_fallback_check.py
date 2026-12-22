#!/usr/bin/env python3
"""N5 (D202): the corpus rows the strict native backend refuses (status strict, native no): `ymm -t` against the VM.

Every row is run on the VM and built with `ymm -t` (the old backend takes a program the strict backend refuses). Outcomes:
  equal    the build prints what the VM prints (the fallback is right for this program)
  error    `-t` stopped with an error (nothing built): allowed, but the error must name the construct and say that `ymm file.ymm` runs it
  DIFFERS  the build prints something else than the VM: a bug (a program the fallback must not build)
usage: scripts/strict_fallback_check.py [-j N] [--ymm PATH] [--only SUBSTRING]
"""
import argparse, concurrent.futures as cf, os, re, shutil, subprocess, sys, tempfile
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import strict_examples_check as C


def one(args):
    ymm, rel = args
    sf = C.strict_path(rel)
    sp = C.src_path(rel)
    base = os.path.basename(sp)
    with tempfile.TemporaryDirectory(dir=os.environ.get("TMPDIR")) as t:
        b = os.path.join(t, "b")
        C.stage(os.path.dirname(sp), b)
        C.overlay(sp, b)
        shutil.copyfile(sf, os.path.join(b, base))
        vm = C.run(ymm, [base], b)
        exe = os.path.join(b, "fb_bin")
        bt = C.run(ymm, ["-t", base, "-o", exe], b, timeout=300)
        if bt[2] != 0 or not os.path.exists(exe):
            msg = (re.search(r"^error.*", bt[1], re.M) or re.search(r".+", bt[1] or "rc %d" % bt[2]))
            return rel, "error", msg.group(0)[:200], bt[1]
        out = C.run(exe, [], b)
        same = C.norm(vm[0]) == C.norm(out[0]) and vm[2] == out[2]
        return rel, "equal" if same else "DIFFERS", "" if same else "vm rc %d / built rc %d" % (vm[2], out[2]), ""


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("-j", type=int, default=2)
    ap.add_argument("--ymm", default=os.path.join(C.REPO, "build", "release", "ymm"))
    ap.add_argument("--only", default="")
    ap.add_argument("-v", action="store_true")
    a = ap.parse_args()
    ymm = os.path.abspath(a.ymm)
    rows = [r for r in C.read_manifest() if r[1] == "strict" and r[2] == "no" and a.only in r[0]]
    res = {"equal": [], "error": [], "DIFFERS": []}
    with cf.ThreadPoolExecutor(a.j) as ex:
        for rel, kind, msg, full in ex.map(one, [(ymm, r[0]) for r in rows]):
            res[kind].append((rel, msg))
            if kind != "equal":
                print(f"{kind:8} {rel}: {msg}")
                if a.v and full: print(full)
    print(f"rows {len(rows)}: equal {len(res['equal'])}, error {len(res['error'])}, DIFFERS {len(res['DIFFERS'])}")
    return 1 if res["DIFFERS"] else 0


if __name__ == "__main__":
    sys.exit(main())
