#!/usr/bin/env python3
"""Build the native C++ of strict programs with -fsanitize=address,undefined and run them: any sanitizer report is a failure.

usage: strict_sanitize.py --ymm build/release/ymm [--jobs 3] [--scratch DIR] PATH...   (PATH: .ymm files or folders)
Leak detection is off (a BigInt box that an overflowing `:=` variable holds at the end of its scope is not freed: see docs/strict-mode-log-s3.md).
The VM library itself is not instrumented; the program, include/ylang/strict_rt.hpp and the generated code are."""
import argparse, concurrent.futures as cf, glob, os, subprocess, sys

ap = argparse.ArgumentParser()
ap.add_argument("--ymm", default="build/release/ymm")
ap.add_argument("--jobs", type=int, default=3)
ap.add_argument("--scratch", default="build/sanitize")
ap.add_argument("paths", nargs="+")
a = ap.parse_args()
R = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
YMM = os.path.abspath(a.ymm)
LIB = os.path.dirname(YMM)
S = os.path.abspath(a.scratch)
os.makedirs(S, exist_ok=True)
files = []
for p in a.paths:
    files += sorted(glob.glob(p + "/*.ymm")) if os.path.isdir(p) else [p]
env = dict(os.environ, YS_THREAD_MAIN="1", TMPDIR=S, ASAN_OPTIONS="detect_leaks=" + os.environ.get("YS_LEAKS", "0") + ":abort_on_error=0", UBSAN_OPTIONS="print_stacktrace=1:halt_on_error=1")

FLAGS = ["-std=c++17", "-O1", "-g", "-w", "-fsanitize=address,undefined", "-fno-sanitize-recover=undefined", "-I" + R + "/include/ylang", "-I" + R + "/include"]
TASK_SRC = [R + "/src/task_rt.cpp", R + "/src/ctx_switch_x86_64.S", R + "/src/strict_task_rt.cpp"]
TASK_OBJ = [f"{S}/rt_{os.path.basename(x)}.o" for x in TASK_SRC]


def build_once():
    """the runtime header as a precompiled header and the task runtime as objects: every program needs them, with the same flags"""
    with open(f"{S}/rt_pch.hpp", "w") as h:
        h.write('#include "ylang/strict_rt.hpp"\n')
    cmds = [["c++"] + FLAGS + ["-x", "c++-header", f"{S}/rt_pch.hpp", "-o", f"{S}/rt_pch.hpp.gch"]] + [["c++"] + FLAGS + ["-c", x, "-o", o] for x, o in zip(TASK_SRC, TASK_OBJ)]
    for p in [subprocess.Popen(c, env=env) for c in cmds]:
        if p.wait():
            sys.exit("the runtime does not compile with the sanitizers")


def one(f):
    n = os.path.basename(f)[:-4]
    cpp = f"{S}/{n}.cpp"
    r = subprocess.run([YMM, "--emit-cpp", "--strict-report"] + (["--release"] if os.environ.get("YS_RELEASE") else []) + [os.path.basename(f), "-o", cpp], cwd=os.path.dirname(os.path.abspath(f)), capture_output=True, text=True, errors="replace")
    if "strict-native: yes" not in r.stderr:
        return n, "skip", "not native"
    exe = f"{S}/{n}.bin"
    # a program that uses native tasks gets the task runtime compiled with the sanitizers too (the fiber-switch annotations of src/task_rt.cpp need them)
    tasks = TASK_OBJ if "strict_task.hpp" in open(cpp, errors="replace").read() else []
    c = subprocess.run(["c++"] + FLAGS + ["-include", f"{S}/rt_pch.hpp", cpp] + tasks + ["-o", exe,
                        "-no-pie", "-Wl,-rpath," + LIB, LIB + "/libylang_core.so", "-lm", "-ldl", "-lrt", "-pthread"], capture_output=True, text=True, errors="replace", env=env, timeout=900)
    if c.returncode:
        return n, "cpp_error", c.stderr[:300]
    try:
        p = subprocess.run([exe], capture_output=True, text=True, errors="replace", env=env, timeout=60, stdin=subprocess.DEVNULL)
    except subprocess.TimeoutExpired:
        return n, "timeout", ""
    bad = [l for l in p.stderr.split("\n") if "runtime error:" in l or "AddressSanitizer" in l or "SUMMARY:" in l]
    for ext in (".bin", ".cpp"):
        try:
            os.remove(f"{S}/{n}{ext}")
        except OSError:
            pass
    return n, ("report" if bad else "clean"), "\n".join(bad[:3])


build_once()
counts = {}
with cf.ThreadPoolExecutor(a.jobs) as ex:
    for n, st, msg in ex.map(one, files):
        counts[st] = counts.get(st, 0) + 1
        if st not in ("clean", "skip"):
            print(f"{st}: {n}: {msg}")
print("sanitizer run:", ", ".join(f"{k} {v}" for k, v in sorted(counts.items())))
sys.exit(1 if any(k not in ("clean", "skip") for k in counts) else 0)
