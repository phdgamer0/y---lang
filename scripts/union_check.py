#!/usr/bin/env python3
"""Every union of two kinds (with and without None) as parameter, result, local and field: does the strict native backend take it, and does the program print what the VM prints?

usage: union_check.py --ymm build/inst/ymm [-j N] [--run] [--only REGEX] [--out DIR]
  --run      build and run each program too and compare it with the VM (minutes; without it only the emitter is asked: seconds)
  --only     the unions whose text matches
Exit status 1 when a union is refused or differs."""
import argparse
import collections
import concurrent.futures as cf
import itertools
import os
import re
import subprocess
import sys
import tempfile

KINDS = {"int": "7", "float": "1.5", "str": '"a"', "bool": "true", "bytes": "bytes([65])", "uint8": "uint8(7)", "int32": "int32(7)", "bigint": "bigint(7)", "list[int]": "[1, 2]", "list[str]": '["a"]',
         "dict[str, int]": '{"a": 1}', "set[int]": "{1, 2}", "tuple[int, str]": '(1, "a")', "A": "A(1)", "B": "B(2)", "Level": "Level.LOW", "function[(int) -> int]": "twice", "Mutex[int]": "Mutex[int](1)",
         "Channel[int]": "Channel[int](1)", "Task[int]": "(spawn twice(1))", "file": 'FileStream.open("/etc/hostname")'}
UNTESTED = ("function[(int) -> int]", "Mutex[int]", "Channel[int]", "Task[int]", "file")  # the language has no `is` for these: they come last, in the else
HEAD = '''#mode=strict
@IMP@define class A: {
   #public:
      define function __construct__(const n: int) -> object: { let self.n: int = n }
   #protected:
   #private:
}
define class B: {
   #public:
      define function __construct__(const m: int) -> object: { let self.m: int = m }
   #protected:
   #private:
}
define class Level: inherits Enum: {
   #public:
      let LOW : int = 10
      let MID
   #protected:
   #private:
}
define function twice(const n: int) -> int: { return n * 2 }
'''


def order(ts):
    return sorted(ts, key=lambda t: 0 if t == "None" else 2 if t in UNTESTED else 1)


def source(ts):
    u = " | ".join(ts)
    vals = [KINDS.get(t, "None") for t in ts]
    picks = "\n".join(f"   if n === {i}: {{ return {v} }}" for i, v in enumerate(vals[:-1]))
    tests = "\n".join(f'   if v is {t}: {{ return "{t}" }}' for t in order(ts)[:-1])
    return HEAD.replace("@IMP@", "import FileStream\n" if "file" in ts else "") + f'''define class H: {{
   #public:
      define function __construct__(const v: {u}) -> object: {{ let self.v: {u} = v }}
   #protected:
   #private:
}}
define function pick(const n: int) -> {u}: {{
{picks}
   return {vals[-1]}
}}
define function kind(const v: {u}) -> str: {{
{tests}
   return "{order(ts)[-1]}"
}}
define function main() -> None: {{
   for const i in 0..{len(ts)} do: {{
      let const x: {u} = pick(i)
      let const h := H(x)
      println(kind(x), kind(h.v))
   }}
}}
'''


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--ymm", required=True)
    ap.add_argument("-j", type=int, default=4)
    ap.add_argument("--run", action="store_true")
    ap.add_argument("--only", default="")
    ap.add_argument("--out")
    a = ap.parse_args()
    ymm = os.path.abspath(a.ymm)
    out = a.out or tempfile.mkdtemp(prefix="union_check")
    os.makedirs(out, exist_ok=True)

    def call(*args):
        return subprocess.run(args, capture_output=True, text=True, stdin=subprocess.DEVNULL, cwd=out)

    def one(ts):
        f = os.path.join(out, "u" + re.sub(r"\W+", "_", "_".join(ts)))
        with open(f + ".ymm", "w") as h:
            h.write(source(ts))
        q = call(ymm, "--emit-cpp", "--strict-report", f + ".ymm", "-o", f + ".cpp")
        t = q.stdout + q.stderr
        if "strict-native: yes" not in t:
            m = re.search(r"strict-native: no: (.*?) at \d", t) or re.search(r"(error\[[^\n]*)", t)
            return ts, m.group(1) if m else t[:150]
        if a.run:
            c = call(ymm, "-t", f + ".ymm", "-o", f + ".bin")
            if c.returncode:
                return ts, "does not build: " + (c.stdout + c.stderr).strip().replace("\n", " ")[-200:]
            n, v = call(f + ".bin"), call(ymm, "--quiet", f + ".ymm")
            if (n.stdout, n.returncode) != (v.stdout, v.returncode):
                return ts, f"differs: native {n.stdout[:60]!r} vm {v.stdout[:60]!r}"
        for s in (".ymm", ".cpp", ".bin"):
            if os.path.exists(f + s):
                os.remove(f + s)
        return ts, ""

    pairs = list(itertools.combinations(KINDS, 2))
    sets = [t for t in pairs + [p + ("None",) for p in pairs] + [(k, "None") for k in KINDS] if sum(x in UNTESTED for x in t) < 2 and re.search(a.only, " | ".join(t))]
    with cf.ThreadPoolExecutor(a.j) as ex:
        res = list(ex.map(one, sets))
    bad = [(" | ".join(t), r) for t, r in res if r]
    for t, r in bad:
        print(f"{t}: {r[:160]}")
    print(f"{len(res) - len(bad)} of {len(res)} unions " + ("native and as in the VM" if a.run else "native"))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
