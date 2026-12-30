#!/usr/bin/env python3
"""Build the native C++ of strict programs with -fsanitize=address,undefined and run them: any sanitizer report is a failure.

usage: strict_sanitize.py [--ymm build/release/ymm] [--jobs 3] [--scratch DIR] PATH...   (PATH: .ymm files or folders)
Built like the programs of scripts/transpile_check.py: -O0, 16 programs per compiler process, binaries cached by content.
Leak detection is off (a BigInt box that an overflowing `:=` variable holds at the end of its scope is not freed: see docs/strict-mode-log-s3.md).
The VM library itself is not instrumented; the program, include/ylang/strict_rt*.hpp and the generated code are."""
import argparse, concurrent.futures as cf, glob, os, shutil, subprocess, sys, threading

os.environ["YMM_CHECK_CXXFLAGS"] = "-g1 -fsanitize=address,undefined -fno-sanitize-recover=undefined"
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import transpile_check as tc

R = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ap = argparse.ArgumentParser()
ap.add_argument("--ymm", default=R + "/build/release/ymm")
ap.add_argument("--jobs", type=int, default=3)
ap.add_argument("--scratch", default=None, help="the build cache (default: the one of transpile_check.py)")
ap.add_argument("paths", nargs="+")
a = ap.parse_args()
files = []
for p in a.paths:
    files += sorted(glob.glob(p + "/*.ymm")) if os.path.isdir(p) else [p]
tc.SLOTS = tc.Slots(a.jobs)
E = tc.Env(a.ymm, a.scratch or tc.default_scratch(a.ymm))
# a program that uses native tasks gets the task runtime compiled with the sanitizers too (the fiber-switch annotations of src/task_rt.cpp need them)
E.task_obj = [E.obj(x, "-O1") for x in ("src/task_rt.cpp", "src/ctx_switch_x86_64.S", "src/strict_task_rt.cpp")]
E.batcher = tc.Batcher(E, 16)
tc.trim(E.scratch)
os.environ.update(YS_THREAD_MAIN="1", ASAN_OPTIONS="detect_leaks=" + os.environ.get("YS_LEAKS", "0") + ":abort_on_error=0", UBSAN_OPTIONS="print_stacktrace=1:halt_on_error=1")


def reports(exe, sb):
    with tc.SLOTS:
        p = subprocess.run([exe], cwd=sb, capture_output=True, text=True, errors="replace", timeout=60, stdin=subprocess.DEVNULL, env=tc.in_slot())
    return [l for l in p.stderr.split("\n") if "runtime error:" in l or "AddressSanitizer" in l or "SUMMARY:" in l]


def one(f):
    n, sdir, sb = os.path.basename(f)[:-4], os.path.dirname(os.path.abspath(f)), None
    try:
        sb = tc.sandbox(E, sdir, n + ".ymm")
        cpp = os.path.join(sb, "__" + n + ".cpp")
        with tc.SLOTS:
            r = subprocess.run([E.ymm, "--emit-cpp", "--strict-report"] + (["--release"] if os.environ.get("YS_RELEASE") else []) + [n + ".ymm", "-o", cpp], cwd=sb, capture_output=True, text=True, errors="replace", env=tc.in_slot())
        if "strict-native: yes" not in r.stderr:
            return n, "skip", "not native"
        text = open(cpp, encoding="utf-8", errors="replace").read()
        exe, err = tc.compile_cpp(E, cpp, text)
        if not exe:
            return n, "cpp_error", err
        bad = reports(exe, sb)
        if bad:  # again with function names and lines
            E.strip = False
            tc.run_compiler(E, cpp, cpp + ".bin", 600, text)
            bad = reports(cpp + ".bin", sb) or bad
        return n, ("report" if bad else "clean"), "\n".join(bad[:3])
    except subprocess.TimeoutExpired:
        return n, "timeout", ""
    finally:
        if sb:
            shutil.rmtree(sb, ignore_errors=True)


counts = {}
with cf.ThreadPoolExecutor(min(a.jobs * 16, 128)) as ex:  # threads that wait for a batch hold no process slot
    for n, st, msg in ex.map(one, files):
        counts[st] = counts.get(st, 0) + 1
        if st not in ("clean", "skip"):
            print(f"{st}: {n}: {msg}")
print("sanitizer run:", ", ".join(f"{k} {v}" for k, v in sorted(counts.items())))
sys.exit(1 if any(k not in ("clean", "skip") for k in counts) else 0)
