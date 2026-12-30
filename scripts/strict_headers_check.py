#!/usr/bin/env python3
"""Checks the runtime headers a native strict program includes (src/transpiler/strict_emit_headers.cpp): for each program the C++ with only the parts it
asked for must compile to the same assembly (-O1) as the C++ with the whole runtime (include/ylang/strict_rt.hpp). A part left out that an overload needed
shows up as a compile error or as a different assembly. Run it after a change to include/ylang/strict_rt_*.hpp or to scripts/gen_emit_layers.py.

usage: strict_headers_check.py [--ymm build/release/ymm] [--jobs 3] [--sample N] program.ymm ...   (default: every 12th program of tests/strict/native)"""
import argparse, glob, os, re, subprocess, sys, tempfile
from concurrent.futures import ThreadPoolExecutor

R = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ap = argparse.ArgumentParser()
ap.add_argument("--ymm", default=R + "/build/release/ymm")
ap.add_argument("--jobs", type=int, default=3)
ap.add_argument("--sample", type=int, default=12)
ap.add_argument("--quick", action="store_true", help="only compile (-fsyntax-only) the program with its parts: finds a missing part, not a different overload; fast enough for every program")
ap.add_argument("--gen", default=os.environ.get("YMM_BENCH_GEN", ""), help="folder of the generated headers (-I), when a program needs one")
ap.add_argument("programs", nargs="*")
a = ap.parse_args()
progs = a.programs or sorted(glob.glob(R + "/tests/strict/native/*.ymm"))[:: a.sample]
FLAGS = ["-std=c++17", "-O1", "-w", "-fPIE", "-ffp-contract=off", "-DYLANG_NO_HEAVY_INCLUDES", "-I" + R + "/include/ylang", "-I" + R + "/include", "-I" + R + "/src"]
tmp = tempfile.mkdtemp(prefix="hdrcheck")


def asm(cpp, out):
    r = subprocess.run(["c++"] + FLAGS + ["-S", cpp, "-o", out], capture_output=True, text=True)
    if r.returncode:
        return "\n".join(l for l in r.stderr.splitlines() if "error" in l)[:600]
    lib = os.path.dirname(os.path.abspath(a.ymm))  # it must also link: an inline function that the part leaves out is an undefined reference
    r = subprocess.run(["c++"] + FLAGS + ["-no-pie", "-rdynamic", cpp, "-o", out + ".bin", "-Wl,-rpath," + lib, lib + "/libylang_core.so", "-lm", "-ldl", "-lrt", "-pthread"], capture_output=True, text=True)
    if os.path.exists(out + ".bin"): os.unlink(out + ".bin")
    if r.returncode:
        return "link: " + "\n".join(l for l in r.stderr.splitlines() if "undefined" in l)[:600]
    return None


def norm(path):
    """name -> the instructions of every function: the order of inline functions follows the order of the headers, so only the bodies are compared (label numbers are ignored)"""
    funcs, name, body = {}, None, []
    for l in open(path):
        l = re.sub(r"\.L([A-Za-z]*)\d+", r".L\1", l)
        m = re.match(r"\s*\.type\s+(\S+), @function", l)
        if m:
            name, body = m.group(1), []
        elif name and re.match(r"\s*\.size\s+" + re.escape(name) + ",", l):
            funcs[name] = body
            name = None
        elif name:
            body.append(l)
    return funcs


def one(p):
    name = os.path.basename(p)[:-4]
    cpp = f"{tmp}/{name}.cpp"
    r = subprocess.run([a.ymm, "--emit-cpp", p, "-o", cpp], capture_output=True, text=True, cwd=os.path.dirname(p))
    if r.returncode or not os.path.exists(cpp):
        return name, "skip", "no native output"
    text = open(cpp).read()
    m = re.search(r'#include "ylang/strict_rt_core.hpp"\n((?:#include [^\n]*\n)*)', text)
    if not m:
        return name, "skip", "whole runtime already"
    keep = "".join(l + "\n" for l in m.group(1).splitlines() if "strict_rt_methods" in l or "strict_task" in l)
    whole = text.replace(m.group(0), '#include "ylang/strict_rt.hpp"\n#include "ylang/strict_rt_files.hpp"\n' + keep, 1)
    open(f"{tmp}/{name}.whole.cpp", "w").write(whole)
    if a.quick:
        r = subprocess.run(["c++"] + FLAGS + ["-fsyntax-only", cpp], capture_output=True, text=True)
        os.unlink(cpp)
        return (name, "ok", "") if not r.returncode else (name, "FAIL", "does not compile with its parts: " + "\n".join(l for l in r.stderr.splitlines() if "error" in l)[:400])
    e1 = asm(cpp, f"{tmp}/{name}.s")
    if e1:
        return name, "FAIL", "does not compile with its parts: " + e1
    e2 = asm(f"{tmp}/{name}.whole.cpp", f"{tmp}/{name}.whole.s")
    if e2:
        return name, "skip", "does not compile with the whole runtime"
    same = norm(f"{tmp}/{name}.s") == norm(f"{tmp}/{name}.whole.s")
    for f in (cpp, f"{tmp}/{name}.whole.cpp", f"{tmp}/{name}.s", f"{tmp}/{name}.whole.s"):
        if same and os.path.exists(f): os.unlink(f)
    return name, "ok" if same else "FAIL", "" if same else f"different assembly (kept in {tmp})"


bad = 0
with ThreadPoolExecutor(a.jobs) as ex:
    res = list(ex.map(one, progs))
for name, st, why in res:
    if st == "FAIL":
        bad += 1
        print("FAIL", name, why)
print(f"{sum(r[1] == 'ok' for r in res)} equal, {sum(r[1] == 'skip' for r in res)} skipped, {bad} failed of {len(res)}")
sys.exit(1 if bad else 0)
