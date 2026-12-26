#!/usr/bin/env python3
"""Speed of the native backend for strict files (docs/strict-mode-log-s3.md): for every program of tests/transpile/bench/strict
  VM time, the same strict source forced through the OLD backend (YMM_STRICT_OLD=1), the NEW backend, and a hand-written C++ version
  (the .cpp beside it), each as best wall time of N runs (default 5) with `perf stat -e instructions:u`; plus the compile time of the
  generated C++ of the old and the new backend at -O0 and -O3.

usage: strict_bench.py [--ymm build/release/ymm] [--runs 5] [--scratch DIR] [prog.ymm ...]
Scratch goes to $YMM_BENCH_SCRATCH (default build/strict_bench). The old backend's C++ is compiled with the precompiled runtime header
(as scripts/transpile_bench.sh does); the new backend's C++ includes only include/ylang/strict_rt.hpp."""
import argparse, glob, hashlib, os, re, shutil, subprocess, sys, time

ap = argparse.ArgumentParser()
ap.add_argument("--ymm", default="build/release/ymm")
ap.add_argument("--runs", type=int, default=5)
ap.add_argument("--scratch", default=os.environ.get("YMM_BENCH_SCRATCH", "build/strict_bench"))
ap.add_argument("--no-vm", action="store_true")
ap.add_argument("--no-old", action="store_true", help="skip the old backend (its compile takes ~10 s a program)")
ap.add_argument("--boxed", action="store_true", help="also build with every library call boxed (YMM_STRICT_BOXED_LIB=1, the S20 path)")
ap.add_argument("--no-o0", action="store_true", help="skip the -O0 compiles")
ap.add_argument("progs", nargs="*")
a = ap.parse_args()
R = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
YMM = os.path.abspath(a.ymm)
LIB = os.path.dirname(YMM)
S = os.path.abspath(a.scratch)
os.makedirs(S + "/pch", exist_ok=True)
INC = ["-I" + R + "/include/ylang", "-I" + R + "/include", "-I" + R + "/src"]
BASE = ["-w", "-std=c++17", "-fPIE", "-DYLANG_NO_HEAVY_INCLUDES"] + os.environ.get("YMM_BENCH_FLAGS", "").split() + INC
LINK = ["-no-pie", "-rdynamic", "-Wl,-rpath," + LIB, LIB + "/libylang_core.so", "-lm", "-ldl", "-lrt", "-pthread"]
env = dict(os.environ, TMPDIR=S)
HEADERS = hashlib.sha1(b"".join(open(h, "rb").read() for h in sorted(glob.glob(R + "/include/ylang/*.hpp"))) + " ".join(BASE).encode()).hexdigest()[:12]  # a precompiled header of older headers must not be measured


def pch(opt):
    d = f"{S}/pch/{opt}-{HEADERS}"
    os.makedirs(d, exist_ok=True)
    if not os.path.exists(d + "/pch.hpp.gch"):
        open(d + "/pch.hpp", "w").write('#include "ylang/transpiler_runtime.hpp"\n')
        subprocess.run(["c++"] + BASE + [opt, "-x", "c++-header", d + "/pch.hpp", "-o", d + "/pch.hpp.gch"], check=True, env=env)
    return d


def compile_(src, out, opt, use_pch):
    cmd = ["c++"] + BASE + [opt]
    if use_pch:
        cmd += ["-I" + pch(opt), "-include", "pch.hpp"]
    cmd += [src, "-o", out] + LINK
    t = time.time()
    r = subprocess.run(cmd, capture_output=True, text=True, env=env)
    if r.returncode:
        print(r.stderr[:2000], file=sys.stderr)
        return None
    return time.time() - t


def run_best(cmd, runs, cwd=None):
    """-> (best wall seconds, instructions:u of that run, stdout)"""
    best, ins, out = None, None, ""
    for _ in range(runs):
        t = time.time()
        p = subprocess.run(["perf", "stat", "-x,", "-e", "instructions:u"] + cmd, capture_output=True, text=True, cwd=cwd)
        dt = time.time() - t
        m = re.search(r"^(\d+),,instructions", p.stderr, re.M)
        if best is None or dt < best:
            best, ins, out = dt, int(m.group(1)) if m else None, p.stdout
    return best, ins, out


progs = a.progs or sorted(glob.glob(R + "/tests/transpile/bench/strict/*.ymm"))
rows = []
for p in progs:
    n = os.path.basename(p)[:-4]
    d = os.path.dirname(os.path.abspath(p))
    res = {"name": n}
    # VM
    if not a.no_vm:
        res["vm"] = run_best([YMM, p], a.runs)
    ref = (res.get("vm") or (None, None, ""))[2]
    ref = "\n".join(l for l in ref.split("\n") if not l.startswith("Program finished"))
    for tag, forced in (("old", True), ("new", False), ("boxed", False)):
        if forced and a.no_old:
            continue
        if tag == "boxed" and not a.boxed:
            continue
        cpp = f"{S}/{n}.{tag}.cpp"
        e = dict(os.environ)
        if forced:
            e["YMM_STRICT_OLD"] = "1"
        if tag == "boxed":
            e["YMM_STRICT_BOXED_LIB"] = "1"
        subprocess.run([YMM, "--emit-cpp", p, "-o", cpp], check=True, capture_output=True, env=e)
        for opt in (("-O3",) if a.no_o0 else ("-O0", "-O3")):
            out = f"{S}/{n}.{tag}{opt}.bin"
            ct = compile_(cpp, out, opt, forced)
            res[f"c_{tag}{opt}"] = ct
            if opt == "-O3" and ct is not None:
                res[tag] = run_best([out], a.runs)
                got = res[tag][2].strip()
                res[tag + "_same"] = (got == ref.strip()) if ref else None
    hc = f"{d}/{n}.cpp"
    if os.path.exists(hc):
        out = f"{S}/{n}.hand.bin"
        if compile_(hc, out, "-O3", False) is not None:
            res["hand"] = run_best([out], a.runs)
    rows.append(res)
    print(res, file=sys.stderr, flush=True)


def f(v):
    return "-" if v is None else f"{v[0]:.3f}s {v[1] / 1e6:.0f}Mi" if v[1] else f"{v[0]:.3f}s"


print("| program | VM | old backend | new backend | boxed lib calls | hand C++ | new / hand | output same (old, new, boxed) |")
print("|---|---|---|---|---|---|---|---|")
for r in rows:
    ratio = "-"
    if r.get("new") and r.get("hand"):
        ratio = f"{r['new'][0] / r['hand'][0]:.2f}x time, {r['new'][1] / r['hand'][1]:.2f}x ins" if r["hand"][1] else f"{r['new'][0] / r['hand'][0]:.2f}x"
    print(f"| {r['name']} | {f(r.get('vm'))} | {f(r.get('old'))} | {f(r.get('new'))} | {f(r.get('boxed'))} | {f(r.get('hand'))} | {ratio} | {r.get('old_same')}, {r.get('new_same')}, {r.get('boxed_same')} |")
print()
print("| program | old -O0 | new -O0 | old -O3 | new -O3 |")
print("|---|---|---|---|---|")
for r in rows:
    g = lambda k: "-" if r.get(k) is None else f"{r[k]:.2f}s"
    print(f"| {r['name']} | {g('c_old-O0')} | {g('c_new-O0')} | {g('c_old-O3')} | {g('c_new-O3')} |")
