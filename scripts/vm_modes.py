#!/usr/bin/env python3
"""Run programs on the VM in several ways and compare (VM audit of references and folding).

usage: vm_modes.py --ymm build/release/ymm [-j N] [--modes run,ymc,nofold,nofold_ymc] [--json out.json] PATH...
PATH: a .ymm file or a directory (recursive). Each program runs in a throw-away copy of its directory,
stdin /dev/null, 60 s timeout. Modes: run (source), ymc (-c, then run the .ymc), nofold (YMM_NO_FOLD=1),
nofold_ymc (compiled with YMM_NO_FOLD=1). Reports: sanitizer reports (ASan/UBSan text in stderr),
crashes (signals), and programs whose stdout or exit status differs between modes (a differing program
is run again; it counts only when each mode repeats its own result).
"""
import hashlib, resource, argparse, concurrent.futures as cf, json, os, re, shutil, subprocess, sys, tempfile

SAN = re.compile(r"ERROR: AddressSanitizer|ERROR: LeakSanitizer|runtime error:|SUMMARY: (Address|Undefined)Sanitizer")
TIMEOUT = 60
TIME = re.compile(r"in [0-9.e+-]+ seconds")


def collect(paths):
    out = []
    for p in paths:
        if os.path.isdir(p):
            for r, _, fs in os.walk(p):
                out += [os.path.join(r, f) for f in fs if f.endswith(".ymm")]
        elif p.endswith(".ymm"):
            out.append(p)
    return sorted(set(out))


CAP = 20000  # kept chars of stdout; the comparison uses a hash of all of it


def run(cmd, cwd, env):
    """returns (rc, stdout-info, stderr tail); output goes to files so a program that prints gigabytes cannot fill memory"""
    def pre():
        resource.setrlimit(resource.RLIMIT_FSIZE, (256 << 20, 256 << 20))
        resource.setrlimit(resource.RLIMIT_CORE, (0, 0))
        if "asan" in cmd[0]:  # a sanitizer build has much bigger C++ frames: give it a big stack so deep recursion hits the VM's own limit first
            resource.setrlimit(resource.RLIMIT_STACK, (1 << 30, resource.RLIM_INFINITY))
    with tempfile.TemporaryFile() as fo, tempfile.TemporaryFile() as fe:
        try:
            r = subprocess.run(cmd, cwd=cwd, env=env, stdin=subprocess.DEVNULL, stdout=fo, stderr=fe, timeout=TIMEOUT, preexec_fn=pre)
            rc = r.returncode
        except subprocess.TimeoutExpired:
            rc = "timeout"
        fo.seek(0, 2)
        size = fo.tell()
        fo.seek(0)
        head = fo.read(CAP)
        h = hashlib.sha1()
        fo.seek(0)
        left = max(0, size - 300)  # the last bytes hold the "finished in N seconds" line: normalised, not hashed raw
        while left > 0:
            chunk = fo.read(min(left, 1 << 20))
            if not chunk:
                break
            h.update(chunk)
            left -= len(chunk)
        tail = fo.read().decode("utf-8", "replace")
        h.update(TIME.sub("in X seconds", tail).encode())
        fe.seek(0, 2)
        n = fe.tell()
        fe.seek(max(0, n - 4000))
        err = fe.read().decode("utf-8", "replace")
    return rc, (h.hexdigest(), head.decode("utf-8", "replace")), err


def one(ymm, prog, modes, work):
    d = os.path.dirname(os.path.abspath(prog))
    tmp = tempfile.mkdtemp(dir=work)
    res = {}
    try:
        cp = os.path.join(tmp, "d")
        shutil.copytree(d, cp, symlinks=True, ignore=shutil.ignore_patterns("*.ymc", "*.yb"))
        name = os.path.basename(prog)
        for m in modes:
            env = dict(os.environ)
            env["ASAN_OPTIONS"] = "detect_leaks=0:detect_stack_use_after_return=1"
            env["UBSAN_OPTIONS"] = "print_stacktrace=1"
            if m.startswith("nofold"):
                env["YMM_NO_FOLD"] = "1"
            if m.endswith("ymc"):
                c = run([ymm, "-c", name], cp, env)
                if c[0] != 0:
                    res[m] = {"rc": "compile-fail:%s" % c[0], "out": "", "hash": "", "san": bool(SAN.search(c[2])), "err": c[2][-600:]}
                    continue
                rc, out, err = run([ymm, name[:-4] + ".ymc"], cp, env)
            else:
                rc, out, err = run([ymm, name], cp, env)
            san = SAN.search(err)
            res[m] = {"rc": rc, "out": out[1] , "hash": out[0], "san": bool(san), "err": err[-1500:] if san or (isinstance(rc, int) and rc < 0) else ""}
    finally:
        shutil.rmtree(tmp, ignore_errors=True)
    return prog, res


def key(r):
    rc = r["rc"]
    return ("cf" if str(rc).startswith("compile-fail") else rc, r["hash"])


def analyze(ymm, work, results, modes):
    """sanitizer reports, crashes (a signal other than the file-size limit of an endless printer), compile failures of
    programs that run fine, and deterministic differences between modes (compile failures are not compared)"""
    sans, crashes, cfails, diffs = [], [], [], []
    for p, r in results.items():
        for m, v in r.items():
            if v["san"]:
                sans.append((p, m))
            if isinstance(v["rc"], int) and v["rc"] < 0 and v["rc"] != -25:
                crashes.append((p, m, v["rc"]))
        ok = {m: v for m, v in r.items() if not str(v["rc"]).startswith("compile-fail")}
        if "run" in r and r["run"]["rc"] == 0 and len(ok) < len(r):
            cfails.append(p)
        if len({key(v) for v in ok.values()}) > 1:
            diffs.append(p)
    real = []
    for p in diffs:
        again = one(ymm, p, modes, work)[1]
        if all(key(again[m]) == key(results[p][m]) for m in modes):
            real.append(p)
    return sans, crashes, cfails, diffs, real


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--ymm", required=True)
    ap.add_argument("-j", type=int, default=4)
    ap.add_argument("--modes", default="run,ymc,nofold")
    ap.add_argument("--json")
    ap.add_argument("--analyze", help="analyse a --json file of an earlier run instead of running (differences are re-run with --ymm)")
    ap.add_argument("--work", default=os.path.join("build", "vmwork"))
    ap.add_argument("paths", nargs="*")
    a = ap.parse_args()
    ymm = os.path.abspath(a.ymm)
    modes = a.modes.split(",")
    os.makedirs(a.work, exist_ok=True)
    results = {}
    if a.analyze:
        results = json.load(open(a.analyze))["results"]
        modes = list(next(iter(results.values())).keys())
    else:
        progs = collect(a.paths)
        with cf.ThreadPoolExecutor(a.j) as ex:
            for i, (p, r) in enumerate(ex.map(lambda p: one(ymm, p, modes, a.work), progs)):
                results[p] = r
                if i % 200 == 0:
                    print("...", i, "/", len(progs), file=sys.stderr, flush=True)
    sans, crashes, cfails, diffs, real = analyze(ymm, a.work, results, modes)
    if a.json:
        json.dump({"results": results, "san": sans, "crashes": crashes, "diffs": real}, open(a.json, "w"))
    print("programs: %d  modes: %s" % (len(results), ",".join(modes)))
    print("sanitizer reports: %d" % len(sans))
    for p, m in sans[:60]:
        print("  SAN", m, p)
    print("crashes (signals): %d" % len(crashes))
    for c in crashes[:60]:
        print("  CRASH", *c)
    print("programs that run but fail to compile with -c: %d" % len(cfails))
    for p in cfails[:60]:
        print("  COMPILEFAIL", p)
    print("mode differences (deterministic): %d  (non-deterministic dropped: %d)" % (len(real), len(diffs) - len(real)))
    for p in real[:80]:
        print("  DIFF", p, [m for m in modes if m in results[p] and key(results[p][m]) != key(results[p][modes[0]])])
    return 0


if __name__ == "__main__":
    sys.exit(main())
