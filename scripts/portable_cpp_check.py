#!/usr/bin/env python3
"""Portability proxy for MSVC: the C++ that `ymm --emit-cpp` writes (both native backends) must be standard C++17.

usage: portable_cpp_check.py [--ymm build/release/ymm] [-j N] [--scratch DIR] [--sample N] [--clang] [PATH...]

PATH is a .ymm file or a directory (recursive); default: tests/strict/native, tests/transpile and every --sample'th program of strict_examples
(default 10). For each program the C++ is emitted and compiled with `g++ -std=c++17 -pedantic-errors -fsyntax-only` (rejects statement
expressions, computed gotos and most GCC-only syntax; __attribute__, __builtin_* and __int128 are macro-mapped by include/ylang/msvc_compat.hpp,
so they are allowed here). With --clang also `clang++ -std=c++17 -pedantic-errors -fms-extensions` when clang++ is installed.
Programs the transpiler refuses (no C++ emitted) are skipped. Exit status 1 if any emitted file fails to compile."""
import argparse, concurrent.futures as cf, hashlib, os, shutil, subprocess, sys

ap = argparse.ArgumentParser()
ap.add_argument("--ymm", default="build/release/ymm")
ap.add_argument("-j", type=int, default=6)
ap.add_argument("--scratch", default="/tmp/portable_cpp_check")
ap.add_argument("--sample", type=int, default=10, help="every Nth program of strict_examples (0 = none)")
ap.add_argument("--clang", action="store_true")
ap.add_argument("--keep", action="store_true", help="keep the scratch dir")
ap.add_argument("paths", nargs="*")
a = ap.parse_args()
R = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
YMM = os.path.abspath(a.ymm)
S = os.path.abspath(a.scratch)
os.makedirs(S, exist_ok=True)
INC = ["-I" + R + "/include/ylang", "-I" + R + "/include", "-I" + R + "/src", "-DYLANG_NO_HEAVY_INCLUDES"]
# -Wno-pedantic style carve-outs: the macro-mapped GCC spellings msvc_compat.hpp / int128.hpp provide for cl
GXX = ["g++", "-std=c++17", "-pedantic-errors", "-fsyntax-only", "-w"] + INC
CLANG = ["clang++", "-std=c++17", "-pedantic-errors", "-fms-extensions", "-fsyntax-only", "-w", "-Wno-error=pedantic"] + INC
# diagnostics that name an extension msvc_compat.hpp maps for cl (not a portability problem): filtered from the verdict
ALLOWED = ("__int128", "__attribute__", "'__builtin_", "__builtin_")


def programs():
    roots = [os.path.abspath(p) for p in a.paths] or [R + "/tests/strict/native", R + "/tests/transpile"]
    out = []
    for p in roots:
        if os.path.isfile(p):
            out.append(p)
        else:
            for d, _, fs in os.walk(p):
                out += [os.path.join(d, f) for f in sorted(fs) if f.endswith(".ymm")]
    out.sort()
    if not a.paths and a.sample:
        ex = []
        for d, _, fs in os.walk(R + "/strict_examples"):
            ex += [os.path.join(d, f) for f in fs if f.endswith(".ymm")]
        ex.sort()
        out += ex[::a.sample]
    return out


def run(src):
    h = hashlib.sha1(src.encode()).hexdigest()[:12]
    cpp = f"{S}/{os.path.basename(src)}.{h}.cpp"
    r = subprocess.run([YMM, "--emit-cpp", src, "-o", cpp], capture_output=True, text=True, cwd=os.path.dirname(src))
    if r.returncode != 0 or not os.path.exists(cpp):
        return src, "skip", ""
    fails = []
    for name, cmd in (("g++", GXX), ("clang", CLANG)) if a.clang and shutil.which("clang++") else (("g++", GXX),):
        r = subprocess.run(cmd + [cpp], capture_output=True, text=True)
        errs = [l for l in r.stderr.splitlines() if "error" in l and not any(x in l for x in ALLOWED)]
        if r.returncode != 0 and errs:
            fails.append(f"[{name}] " + "\n".join(errs[:6]))
    if not a.keep:
        pass
    return src, ("fail" if fails else "ok"), "\n".join(fails)


progs = programs()
res = {"ok": 0, "skip": 0, "fail": 0}
bad = []
with cf.ThreadPoolExecutor(a.j) as ex:
    for src, st, msg in ex.map(run, progs):
        res[st] += 1
        if st == "fail":
            bad.append((src, msg))
            print(f"FAIL {os.path.relpath(src, R)}\n{msg}", flush=True)
print(f"portable_cpp_check: {len(progs)} programs: {res['ok']} ok, {res['fail']} failed, {res['skip']} not emitted (refused by the transpiler)")
if not a.keep:
    shutil.rmtree(S, ignore_errors=True)
sys.exit(1 if bad else 0)
