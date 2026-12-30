#!/usr/bin/env python3
"""Native strict backend against hand-written C++ for the applications (apps/<name>/hand/main.cpp, see HAND-CPP.md).
For every app: build the y-- program with `ymm -t` (cached by source hash), build the hand version with the flags `ymm -t` uses for its
own output (the transpiled_bin target: -std=c++17 -O3 -DNDEBUG -w -fPIE -ffp-contract=off, the inlining limits and -flto=auto, linked -no-pie; CMakeLists.txt, src/yrun.cpp), run the heavy case of the table below,
check stdout and exit status are equal, print best-of-N time (CPU time user+system, wall time for glimmer), instructions:u (perf stat), peak memory (max RSS) and native / hand.
An app the strict backend refuses is reported with the reason and not measured as native. --vm adds one VM run (can take minutes).

usage: app_bench.py [--ymm build/release/ymm] [--runs 5] [--scratch DIR] [--vm] [--rebuild] [app ...]"""
import argparse, glob, hashlib, os, re, subprocess, sys, tempfile, time

R = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
# app: (arguments of the heavy case, stdin file or None, arguments of the lighter case the VM can do in seconds, its stdin). Run inside apps/<app>.
# A stdin written FILE:N means the first N lines of FILE.
CASES = {
    "sudoku": (["solve", "hard.txt"], None, ["solve", "p.txt"], None),
    "wordle": (["words.txt", "bench"], None, ["words.txt", "bench", "60"], None),
    "sweeper": (["60", "40", "200", "3"], "big.txt", ["60", "40", "200", "3"], "big.txt:1500"),
    "chess": ([], "heavy.txt", [], "perft.txt"),
    "glimmer": (["data/balls.txt", "640", "384", "4"], None, ["data/balls.txt", "160", "96", "2"], None),
    "bourse": (["simulate", "100000", "7"], None, ["simulate", "30000", "7"], None),
    "tarn": (["t/heavy.tn"], None, ["t/bench.tn"], None),
    "calc": ([], "heavy.txt", [], "heavy.txt:16"),
    "snake": (["--wrap", "--quiet", "--size", "1000x1000", "heavy.txt"], None, ["--wrap", "--quiet", "--size", "300x300", "light.txt"], None),
    "twenty48": (["auto", "3", "1"], None, ["auto", "2", "5", "150"], None),
    "topview": (["between", "/tmp/topview_heavy/rec1", "/tmp/topview_heavy/rec2", "2", "tree"], None, ["between", "/tmp/topview_heavy/rec1", "/tmp/topview_heavy/rec2", "2", "cpu"], None),
    "logmill": (["race", "300000", "7"], None, ["race", "50000", "7"], None),
    "cavern": (["heavy_world.txt"], "heavy.txt", ["heavy_world.txt"], "light.txt"),
    "ledger": (["bench", "60000", "7"], None, ["bench", "10000", "7"], None),
    "ydb": (["--bench", "50000"], None, ["--bench", "5000"], None),
}
# libraries a hand version needs besides the C++ runtime
HAND_LIBS = {"logmill": ["-lz"], "ledger": ["-lpcre2-8"]}
# commands that make the files of a case (run inside apps/<app> when a file is missing)
PREPARE = {"topview": ("/tmp/topview_heavy/rec2", ["python3", "hand/gen_rec.py", "/tmp/topview_heavy", "15000"])}
# apps whose time is wall time (they start threads)
WALL_TIME = {"glimmer", "logmill"}
ap = argparse.ArgumentParser()
ap.add_argument("--ymm", default=R + "/build/release/ymm")
ap.add_argument("--runs", type=int, default=5)
ap.add_argument("--scratch", default=os.environ.get("YMM_BENCH_SCRATCH", R + "/build/app_bench"))
ap.add_argument("--vm", action="store_true", help="one VM run per app (timeout 600 s)")
ap.add_argument("--rebuild", action="store_true")
ap.add_argument("--gen", default=os.environ.get("YMM_BENCH_GEN", "/tmp/b_hunta/gen"), help="the generated-headers folder of the CMake build dir (-I)")
ap.add_argument("--pch", action="store_true", help="build with `ymm -t` (the dev tree compiles with a precompiled header, which makes the code 30-50%% slower than the installed `ymm -t`); default: emit the C++ and compile it with the hand version's flags")
ap.add_argument("apps", nargs="*")
a = ap.parse_args()
YMM = os.path.abspath(a.ymm)
S = os.path.abspath(a.scratch)
os.makedirs(S, exist_ok=True)
FLAGS = ["-std=c++17", "-O3", "-DNDEBUG", "-w", "-fPIE", "-ffp-contract=off", "--param=early-inlining-insns=60", "--param=inline-unit-growth=100", "-fno-stack-protector", "-flto=auto"]  # those of `ymm -t` (src/yrun.cpp)
env = dict(os.environ, TMPDIR=S)
if os.path.isdir(R + "/build/yenv-home"):
    env.setdefault("YENV_HOME", R + "/build/yenv-home")


def run_once(cmd, cwd, stdin):
    """-> (wall, instructions, max rss KB, stdout, rc)"""
    tf = tempfile.NamedTemporaryFile(dir=S, delete=False).name
    t = time.time()
    with (open(stdin, "rb") if stdin else open(os.devnull, "rb")) as fin:
        p = subprocess.run(["perf", "stat", "-x,", "-e", "instructions:u", "/usr/bin/time", "-f", "%e %U %S %M", "-o", tf] + cmd, stdin=fin, capture_output=True, cwd=cwd, env=env, timeout=900)
    last = open(tf).read().strip().split("\n")[-1].split()
    # the program's own time (without perf) and peak memory. The machine is shared: the time is user + system CPU time, which a busy
    # machine changes less than wall time; glimmer starts a thread per core, so its time is wall time
    dt, rss = (float(last[0]) if THREADED else float(last[1]) + float(last[2])), int(last[3])
    os.unlink(tf)
    m = re.search(rb"^(\d+),,instructions", p.stderr, re.M)
    return dt, int(m.group(1)) if m else None, rss, p.stdout, p.returncode


def best(cmd, cwd, stdin, runs):
    res = [run_once(cmd, cwd, stdin) for _ in range(runs)]
    b = min(res, key=lambda r: r[0])
    return dict(t=b[0], ins=b[1], rss=max(r[2] for r in res), out=b[3], rc=b[4])


def strict_report(app):
    r = subprocess.run([YMM, "--emit-cpp", "--strict-report", "src/main.ymm", "-o", "/dev/null"], cwd=f"{R}/apps/{app}", capture_output=True, text=True, env=env)
    m = re.search(r"^strict-native: (.*)$", r.stdout + r.stderr, re.M)
    return m.group(1).strip() if m else "no strict-native line"


def build_native(app):
    d = f"{R}/apps/{app}"
    h = hashlib.sha1()
    for dp, _, fs in sorted(os.walk(d + "/src")):
        for f in sorted(fs):
            h.update(open(os.path.join(dp, f), "rb").read())
    st = os.stat(YMM)
    h.update(f"{st.st_size}{st.st_mtime_ns}{a.pch}".encode())
    for hp in sorted(glob.glob(R + "/include/ylang/strict_rt*.hpp") + [R + "/include/ylang/ordtable.hpp", R + "/include/ylang/strict_native_rt.hpp"]):
        h.update(open(hp, "rb").read())
    out = f"{S}/{app}.{h.hexdigest()[:10]}.bin"
    if a.rebuild or not os.path.exists(out):
        t = time.time()
        if a.pch:
            r = subprocess.run([YMM, "-t", "src/main.ymm", "-o", out], cwd=d, capture_output=True, text=True, env=env)
        else: # the emitted C++ compiled as the installed `ymm -t` does (no precompiled header), with the flags of the hand version
            r = subprocess.run([YMM, "--emit-cpp", "src/main.ymm", "-o", out + ".cpp"], cwd=d, capture_output=True, text=True, env=env)
            if not r.returncode:
                lib = os.path.dirname(YMM)
                r = subprocess.run(["c++"] + FLAGS + ["-DYLANG_NO_HEAVY_INCLUDES", "-I" + a.gen, "-I" + R + "/include/ylang", "-I" + R + "/include", "-I" + R + "/src", out + ".cpp", "-o", out,
                                   "-no-pie", "-rdynamic", "-Wl,-rpath," + lib, lib + "/libylang_core.so", "-lm", "-ldl", "-lrt", "-pthread"], capture_output=True, text=True, env=env)
        if r.returncode:
            print(r.stdout[-1500:], r.stderr[-1500:], file=sys.stderr)
            return None
        print(f"  built {app} native in {time.time() - t:.0f} s", file=sys.stderr)
    return out


def build_hand(app, variant=()):
    src = f"{R}/apps/{app}/hand/main.cpp"
    if not os.path.exists(src):
        return None
    out = f"{S}/{app}.hand.bin"
    r = subprocess.run(["c++"] + FLAGS + list(variant) + [src, "-o", out, "-no-pie", "-pthread"] + HAND_LIBS.get(app, []), capture_output=True, text=True, env=env)
    if r.returncode:
        print(r.stderr[:2000], file=sys.stderr)
        return None
    return out


THREADED = False
rows = []
for app in a.apps or list(CASES):
    row = dict(app=app)
    rows.append(row)
    case = CASES.get(app)
    THREADED = app in WALL_TIME
    if app in PREPARE and not os.path.exists(PREPARE[app][0]):
        subprocess.run(PREPARE[app][1], cwd=f"{R}/apps/{app}", check=True)
    hand = build_hand(app)
    d = f"{R}/apps/{app}"
    if case is None:
        row["note"] = "no heavy case configured"
    cwd = d
    strict = strict_report(app)
    row["strict"] = strict
    if case:
        args, stdin, vargs, vstdin = case

        def stdin_path(spec):
            if not spec:
                return None
            f, _, n = spec.partition(":")
            if not n:
                return f"{d}/{f}"
            out = f"{S}/{app}.stdin.{n}"
            open(out, "w").writelines(open(f"{d}/{f}").readlines()[:int(n)])
            return out

        stdin, vstdin = stdin_path(stdin), stdin_path(vstdin)
        if hand:
            row["hand"] = best([hand] + args, cwd, stdin, a.runs)
        if strict == "yes":
            nat = build_native(app)
            if nat:
                row["native"] = best([nat] + args, cwd, stdin, a.runs)
        if a.vm:
            try:
                t = time.time()
                p = subprocess.run([YMM, "--quiet", "src/main.ymm"] + vargs, stdin=open(vstdin, "rb") if vstdin else subprocess.DEVNULL, capture_output=True, cwd=cwd, env=env, timeout=600)
                row["vm"] = dict(t=time.time() - t, out=p.stdout, rc=p.returncode)
                if hand:
                    row["hand_vm"] = best([hand] + vargs, cwd, vstdin, a.runs)
            except subprocess.TimeoutExpired:
                row["vm"] = None
    h, n, v = row.get("hand"), row.get("native"), row.get("vm")
    if h and n:
        row["same"] = h["out"] == n["out"] and h["rc"] == n["rc"]
    if v and row.get("hand_vm"):
        row["vm_same"] = row["hand_vm"]["out"] == v["out"] and row["hand_vm"]["rc"] == v["rc"]
    print(f"  {app}: strict={strict}", file=sys.stderr, flush=True)

fmt = lambda x, k: "-" if not x else {"t": f"{x['t']:.3f} s", "ins": f"{x['ins'] / 1e6:.0f} Mi" if x["ins"] else "-", "rss": f"{x['rss'] / 1024:.1f} MB"}[k]
print("VM column: one run of the lighter case of the table in this script (the heavy case would take minutes), wall time; the output is compared with the hand version on that case.")
print("| app | strict backend | VM | native | hand C++ | time native/hand | instructions native/hand | memory native / hand | output equal |")
print("|---|---|---|---|---|---|---|---|---|")
for r in rows:
    h, n, v = r.get("hand"), r.get("native"), r.get("vm")
    tr = f"{n['t'] / h['t']:.2f}x" if h and n else "-"
    ir = f"{n['ins'] / h['ins']:.2f}x" if h and n and n["ins"] and h["ins"] else "-"
    mem = f"{n['rss'] / 1024:.1f} / {h['rss'] / 1024:.1f} MB" if h and n else "-"
    vm_s = "%.1f s" % v["t"] if v else "-"
    same = {True: "yes", False: "NO", None: "-"}[r.get("same")]
    if "vm_same" in r:
        same += "; VM " + ("yes" if r["vm_same"] else "NO")
    print(f"| {r['app']} | {r['strict']} | {vm_s} | {fmt(n, 't')}, {fmt(n, 'ins')} | {fmt(h, 't')}, {fmt(h, 'ins')} | {tr} | {ir} | {mem} | {same} |")
