#!/usr/bin/env python3
"""Every line of apps/<name>/cases on the VM, as a native program and with the handwritten C++ version: stdout and exit status must be equal.

A line holds the arguments of one run, `< file` names the text for stdin, `-` alone means no argument. Each run gets its own copy of the app's folder, so runs
that write files do not meet. usage: scripts/app_cases.py [--ymm build/release/ymm] [--gen DIR] [-j N] [--no-vm] [apps ...]
(--gen: the generated-headers folder of the CMake build dir; compilers come from PATH)
"""
import argparse, concurrent.futures as cf, os, re, shlex, shutil, subprocess, sys, tempfile

R = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ap = argparse.ArgumentParser()
ap.add_argument("--ymm", default=R + "/build/release/ymm")
ap.add_argument("--gen", default=os.environ.get("YMM_BENCH_GEN", ""))
ap.add_argument("-j", type=int, default=4)
ap.add_argument("--no-vm", action="store_true")
ap.add_argument("apps", nargs="*")
a = ap.parse_args()
YMM, LIB = os.path.abspath(a.ymm), os.path.dirname(os.path.abspath(a.ymm))
src = open(R + "/scripts/app_bench.py").read()
LIBS = eval(re.search(r"(?m)^HAND_LIBS = (.*)$", src).group(1))
FLAGS = ["-std=c++17", "-O2", "-DNDEBUG", "-w", "-ffp-contract=off", "-pthread"]
apps = a.apps or sorted(n for n in os.listdir(R + "/apps") if os.path.exists(f"{R}/apps/{n}/hand/main.cpp") and os.path.exists(f"{R}/apps/{n}/cases"))
W = tempfile.mkdtemp(prefix="app_cases_")


def build(job):
    app, kind = job
    out = f"{W}/{app}.{kind}"
    if kind == "hand":
        cmd = ["c++"] + FLAGS + [f"{R}/apps/{app}/hand/main.cpp", "-o", out] + LIBS.get(app, [])
    else:
        r = subprocess.run([YMM, "--emit-cpp", "--strict-report", "src/main.ymm", "-o", out + ".cpp"], cwd=f"{R}/apps/{app}", capture_output=True, text=True)
        if r.returncode or "strict-native: yes" not in r.stdout + r.stderr:
            return f"{app}: not strict native: {(r.stdout + r.stderr)[-300:]}"
        cmd = ["c++"] + FLAGS + ["-DYLANG_NO_HEAVY_INCLUDES"] + (["-I" + a.gen] if a.gen else []) + [f"-I{R}/include/ylang", f"-I{R}/include", f"-I{R}/src", out + ".cpp", "-o", out,
               "-rdynamic", "-Wl,-rpath," + LIB, LIB + "/libylang_core.so", "-lm", "-ldl", "-lrt"]
    r = subprocess.run(cmd, capture_output=True, text=True)
    return f"{app} {kind}: {r.stderr[:600]}" if r.returncode else ""


def run(job):
    app, k, line, kind = job
    args, inp = re.fullmatch(r"(.*?)(?:(?:^| +)< (\S+))?", line).groups("") # (a `<` inside an argument is no redirection)
    args = [x for x in shlex.split(args) if x != "-"]
    d = f"{W}/{app}.{k}.{kind}.d"
    shutil.copytree(f"{R}/apps/{app}", d, ignore=shutil.ignore_patterns("hand"))
    os.makedirs(d + "/work", exist_ok=True)  # some cases write into it
    cmd = [YMM, "--quiet", "src/main.ymm"] + args if kind == "vm" else [f"{W}/{app}.{kind}"] + args
    with open(f"{d}/{inp}" if inp else os.devnull, "rb") as f:
        try:
            p = subprocess.run(cmd, stdin=f, capture_output=True, cwd=d, timeout=300)
            res = (p.stdout, p.returncode)
        except subprocess.TimeoutExpired:
            res = (b"timeout", -1)
    shutil.rmtree(d)
    return res


bad = 0
with cf.ThreadPoolExecutor(a.j) as ex:
    for msg in ex.map(build, [(n, k) for n in apps for k in ("native", "hand")]):
        if msg:
            print("BUILD", msg)
            bad += 1
    if not bad:
        kinds = ["native", "hand"] + ([] if a.no_vm else ["vm"])
        jobs = [(n, k, l.strip()) for n in apps for k, l in enumerate(open(f"{R}/apps/{n}/cases").read().split("\n")) if l.strip()]
        res = dict(zip([(j, kd) for j in jobs for kd in kinds], ex.map(run, [j + (kd,) for j in jobs for kd in kinds])))
        for n in apps:
            mine = [j for j in jobs if j[0] == n]
            diff = [(j, kd) for j in mine for kd in kinds[1:] if res[(j, kd)] != res[(j, "native")] and not (kd == "hand" and j[2].endswith(".png"))]  # (glimmer's hand version writes no picture)
            for j, kd in diff[:4]:
                x, y = res[(j, "native")], res[(j, kd)]
                print(f"DIFFERS {n} `{j[2]}`: native rc {x[1]}, {kd} rc {y[1]}")
                for p, q in zip(x[0].split(b"\n"), y[0].split(b"\n")):
                    if p != q:
                        print("   native", p[:120], f"\n   {kd:6}", q[:120])
                        break
            bad += len(diff)
            print(f"{n}: {len(mine)} cases, {len(diff)} differences")
shutil.rmtree(W)
print("app cases:", "ok" if not bad else f"{bad} problems")
sys.exit(1 if bad else 0)
