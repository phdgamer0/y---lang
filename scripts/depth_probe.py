#!/usr/bin/env python3
"""Deepest recursion that succeeds, per calling shape, in the VM and in the transpiled program.

usage: depth_probe.py --ymm build/release/ymm [--scratch DIR] [--only SHAPE,...]
Each shape is a small program with `go(n)` that recurses n levels; main binary-searches the largest n that does not raise an error
(like examples/ch08/limit.ymm) and then prints the message of the error at 60,000. Prints `shape  VM  native`.
The native side is built by transpile_check.py (-O0, its build cache); its run directory keeps the binaries.
"""
import argparse, os, subprocess, sys, shutil, glob

def CLS(body, init="let self.c = None"):
    return ("define class W: {\n   #public:\n      define function __construct__(n = 0): { let self.n = n\n " + init + " }\n" + body +
            "   #private:\n   #protected:\n}\n")

def cls2(name, members):
    return "define class " + name + ": {\n   #public:\n" + members + "   #private:\n   #protected:\n}\n"

SHAPES = {
"direct": "define function go(n): { if n === 0: { return 0 }\n return 1 + go(n - 1) }",
"via_value": "define function f(n): { if n === 0: { return 0 }\n let g = f\n return 1 + g(n - 1) }\ndefine function go(n): { return f(n) }",
"param_fn": "define function f(n, h): { if n === 0: { return 0 }\n return 1 + h(n - 1, h) }\ndefine function go(n): { return f(n, f) }",
"lambda_global": "let L = define lambda function(n): { if n === 0: { return 0 }\n return 1 + L(n - 1) }\ndefine function go(n): { return L(n) }",
"lambda_typed": "let L = define lambda function(n: int, t = 0): { if n === 0: { return t }\n return L(n - 1, t + 1) }\ndefine function go(n): { return L(n) }",
"method_self": CLS("      define function walk(n): { if n === 0: { return 0 }\n return 1 + self.walk(n - 1) }\n") + "define function go(n): { return W().walk(n) }",
"method_bound": CLS("      define function walk(n): { if n === 0: { return 0 }\n let m = self.walk\n return 1 + m(n - 1) }\n") + "define function go(n): { return W().walk(n) }",
"method_default": CLS("      define function walk(n, e = 0, k = 1): { if n === 0: { return 0 }\n return 1 + self.walk(n - 1, k = 2) }\n") + "define function go(n): { return W().walk(n) }",
"method_stored_outside": CLS("      define function walk(n): { if n === 0: { return 0 }\n return 1 + self.walk(n - 1) }\n") + "define function go(n): { let w = W()\n let m = w.walk\n return m(n) }",
"overload": "define function f(n: int): { if n === 0: { return 0 }\n return 1 + f(n - 1) }\ndefine function f(s: string): { return 0 }\ndefine function go(n): { return f(n) }",
"ref_param": "define function f(@a): { if a === 0: { return 0 }\n let b = a - 1\n return 1 + f(@b) }\ndefine function go(n): { let x = n\n return f(@x) }",
"cached": "define cached function f(n, t): { if n === 0: { return 0 }\n return 1 + f(n - 1, t) }\ndefine function go(n): { return f(n, n) }",
"ctor": CLS("", "if n > 0: { let self.c = W(n - 1) } else: { let self.c = None }") + "define function go(n): { W(n)\n return 0 }",
"ctor_via_method": cls2("W", "      define function __construct__(n): { let self.v = 0\n if n > 0: { self.v = self.make(n - 1) } }\n      define function make(n): { return W(n).v }\n") + "define function go(n): { W(n)\n return 0 }",
"magic_plus": cls2("V", "      define function __construct__(n): { let self.n = n }\n      define function __plus__(o): { if o.n === 0: { return 0 }\n return 1 + (self + V(o.n - 1)) }\n") + "define function go(n): { return V(0) + V(n) }",
"magic_str": cls2("N", "      define function __construct__(n): { let self.n = n }\n      define function __to_string__(): { if self.n === 0: { return \"x\" }\n return string(N(self.n - 1)) }\n") + "define function go(n): { return string(N(n)) }",
"magic_display_print": cls2("N", "      define function __construct__(n): { let self.n = n }\n      define function __display__(): { if self.n === 0: { return \"x\" }\n return string(N(self.n - 1)) }\n") + "define function go(n): { return length(string(N(n))) }",
"dtor": "let hit = []\n" + cls2("D", "      define function __construct__(n): { let self.n = n }\n      define function __destruct__(): { if self.n > 0: { let x = D(self.n - 1) } else: { hit.append(1) } }\n") + "define function go(n): { hit.clear()\n let d = D(n)\n delete d\n if length(hit) === 0: { throw RecursionError, \"dtor chain cut\" }\n return 0 }",
"mutual_fn_method": CLS("      define function m(n): { if n === 0: { return 0 }\n return 1 + f(n - 1) }\n") + "define function f(n): { if n === 0: { return 0 }\n return 1 + W().m(n - 1) }\ndefine function go(n): { return f(n) }",
"try_catch": "define function f(n): { if n === 0: { return 0 }\n try: { return 1 + f(n - 1) } catch ValueError do: { return -1 } }\ndefine function go(n): { return f(n) }",
"try_finally": "define function f(n): { if n === 0: { return 0 }\n try: { return 1 + f(n - 1) } finally do: { let q = 1 } }\ndefine function go(n): { return f(n) }",
"comprehension": "define function f(n): { if n === 0: { return 0 }\n return 1 + [f(n - 1) for i in 0..1][0] }\ndefine function go(n): { return f(n) }",
"builtin_map_lambda": "let tot = define lambda function(n): { if n === 0: { return 0 }\n return 1 + [n - 1].map(tot)[0] }\ndefine function go(n): { return tot(n) }",
"builtin_map_fn": "define function f(n): { if n === 0: { return 0 }\n return 1 + [n - 1].map(f)[0] }\ndefine function go(n): { return f(n) }",
"nested_fn": "define function go(n): { define function inner(k): { if k === 0: { return 0 }\n return 1 + inner(k - 1) }\n return inner(n) }",
"typed_fn": "define function f(n: int) -> int: { if n === 0: { return 0 }\n return 1 + f(n - 1) }\ndefine function go(n): { return f(n) }",
"default_args": "define function f(n, a = 1, b = 2): { if n === 0: { return 0 }\n return 1 + f(n - 1, b = 3) }\ndefine function go(n): { return f(n) }",
"varargs": "define function f(n, *r): { if n === 0: { return 0 }\n return 1 + f(n - 1, 1, 2) }\ndefine function go(n): { return f(n) }",
"magic_call": cls2("S", "      define function __construct__(): { let self.z = 0 }\n      define function __call__(n): { if n === 0: { return 0 }\n return 1 + self(n - 1) }\n") + "define function go(n): { let s = S()\n return s(n) }",
}

SHAPES.update({
"magic_less": cls2("V", "      define function __construct__(n): { let self.n = n }\n      define function __less__(o): { if self.n === 0: { return true }\n return V(self.n - 1) < o }\n") + "define function go(n): { V(n) < V(n)\n return 0 }",
"magic_equals": cls2("V", "      define function __construct__(n): { let self.n = n }\n      define function __equals__(o): { if self.n === 0: { return true }\n return V(self.n - 1) == o }\n") + "define function go(n): { V(n) == V(n)\n return 0 }",
"magic_at": cls2("V", "      define function __construct__(n): { let self.n = n }\n      define function __at__(i): { if i === 0: { return 0 }\n return 1 + self[i - 1] }\n") + "define function go(n): { return V(0)[n] }",
"magic_neg": cls2("V", "      define function __construct__(n): { let self.n = n }\n      define function __negative__(): { if self.n === 0: { return 0 }\n let q = -V(self.n - 1)\n return 1 + q }\n") + "define function go(n): { return -V(n) }",
"magic_plus_eq": cls2("V", "      define function __construct__(n): { let self.n = n }\n      define function __plus_eq__(o): { if o.n > 0: { let t = V(0)\n t += V(o.n - 1) } }\n") + "define function go(n): { let a = V(0)\n a += V(n)\n return 0 }",
"magic_r_plus": cls2("V", "      define function __construct__(n): { let self.n = n }\n      define function __r_plus__(o): { if self.n === 0: { return 0 }\n return 1 + (1 + V(self.n - 1)) }\n") + "define function go(n): { return 1 + V(n) }",
"ref_via_value": "define function f(@a): { if a === 0: { return 0 }\n let g = f\n let b = a - 1\n return 1 + g(@b) }\ndefine function go(n): { let x = n\n return f(@x) }",
"cached_via_value": "define cached function f(n, t): { if n === 0: { return 0 }\n let g = f\n return 1 + g(n - 1, t) }\ndefine function go(n): { return f(n, n) }",
"cached_lambda": "let L = define cached lambda function(n, t): { if n === 0: { return 0 }\n return 1 + L(n - 1, t) }\ndefine function go(n): { return L(n, n) }",
"ref_lambda": "let L = define lambda function(@a): { if a === 0: { return 0 }\n let b = a - 1\n return 1 + L(@b) }\ndefine function go(n): { let x = n\n return L(@x) }",
"ref_method": CLS("      define function walk(@a): { if a === 0: { return 0 }\n let b = a - 1\n return 1 + self.walk(@b) }\n") + "define function go(n): { let x = n\n return W().walk(@x) }",
"cached_method": CLS("      define cached function walk(n, t): { if n === 0: { return 0 }\n return 1 + self.walk(n - 1, t) }\n") + "define function go(n): { return W().walk(n, n) }",
"ctor_kw": CLS("", "if n > 0: { let self.c = W(n = n - 1) } else: { let self.c = None }") + "define function go(n): { W(n)\n return 0 }",
})

SHAPES.update({
"magic_iadd_via_plus": cls2("V", "      define function __construct__(n): { let self.n = n }\n      define function __plus__(o): { if o.n === 0: { return 0 }\n let t = V(0)\n t += V(o.n - 1)\n return 1 + t }\n") + "define function go(n): { let a = V(0)\n a += V(n)\n return 0 }",
"magic_has": cls2("V", "      define function __construct__(n): { let self.n = n }\n      define function __has__(x): { if x === 0: { return true }\n return (x - 1) is in self }\n") + "define function go(n): { n is in V(0)\n return 0 }",
"magic_bool": cls2("V", "      define function __construct__(n): { let self.n = n }\n      define function __to_bool__(): { if self.n === 0: { return true }\n if V(self.n - 1): { return true }\n return false }\n") + "define function go(n): { if V(n): { return 1 }\n return 0 }",
"magic_put": cls2("V", "      define function __construct__(n): { let self.n = n }\n      define function __put__(i, v): { if i > 0: { let t = V(0)\n t[i - 1] = v } }\n") + "define function go(n): { let a = V(0)\n a[n] = 1\n return 0 }",
"magic_incr": cls2("V", "      define function __construct__(n): { let self.n = n }\n      define function __increment__(): { if self.n > 0: { let t = V(self.n - 1)\n t++ } }\n") + "define function go(n): { let a = V(n)\n a++\n return 0 }",
"dtor_hit": "let hit = []\n" + cls2("D", "      define function __construct__(n): { let self.n = n }\n      define function __destruct__(): { if self.n > 0: { let x = D(self.n - 1) } else: { hit.append(1) } }\n") + "define function go(n): { clear(hit)\n let d = D(n)\n delete d\n if length(hit) === 0: { throw RecursionError, \"dtor chain cut\" }\n return 0 }",
})
HARNESS_V = """
define function deepest(zfn, lo, hi): {
   while lo < hi do: {
      let mid = (lo + hi + 1) // 2
      let ok = true
      try: { zfn(mid) } catch RecursionError then do: { ok = false } catch Error as e do: { ok = false
         println("other:", e.message) }
      if ok: { lo = mid } else: { hi = mid - 1 }
   }
   return lo
}
define function main(): {
   println("DEPTH", deepest(go, 1, 60000))
   try: { go(60000) } catch Error as e do: { println("ERR", e.message) }
}
"""
# the same search with `go` called by name from main (no function value in between)
HARNESS_D = """
define function main(): {
   let lo = 1
   let hi = 60000
   while lo < hi do: {
      let mid = (lo + hi + 1) // 2
      let ok = true
      try: { go(mid) } catch RecursionError then do: { ok = false } catch Error as e do: { ok = false
         println("other:", e.message) }
      if ok: { lo = mid } else: { hi = mid - 1 }
   }
   println("DEPTH", lo)
   try: { go(60000) } catch Error as e do: { println("ERR", e.message) }
}
"""

def run(cmd, cwd=None):
    try:
        p = subprocess.run(cmd, capture_output=True, text=True, timeout=120, cwd=cwd)
        out = p.stdout.strip().replace("\n", " | ").split(" | Program finished")[0]
        return out + ("" if p.returncode == 0 else " [rc=%d %s]" % (p.returncode, p.stderr[-120:].replace("\n", " ")))
    except subprocess.TimeoutExpired:
        return "TIMEOUT"

def short(o):
    import re
    m = re.search(r"DEPTH (\d+)", o)
    e = "20000" if "20000 nested" in o else "500" if "500 nested" in o else "none" if "ERR" not in o else "other"
    if not m: return "?? " + o[:60]
    return "%s (%s)" % (m.group(1), e) + (" +other" if "other:" in o else "")

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--ymm", required=True)
    ap.add_argument("--scratch", default="build/depth_probe")
    ap.add_argument("--only", default="")
    a = ap.parse_args()
    only = [s for s in a.only.split(",") if s]
    scratch = os.path.abspath(a.scratch)
    shutil.rmtree(scratch, ignore_errors=True)
    src = os.path.join(scratch, "src")
    os.makedirs(src)
    names = [n for n in SHAPES if not only or n in only]
    for n in names:
        for suf, h in (("", HARNESS_V), ("_d", HARNESS_D)):
            open(os.path.join(src, n + suf + ".ymm"), "w").write(SHAPES[n] + "\n" + h)
    ymm = os.path.abspath(a.ymm)
    import transpile_check as tc
    env = tc.Env(ymm, os.path.join(scratch, "s"))
    env.ensure_pch()
    print("%-24s %-18s %-18s %-18s %-18s" % ("shape", "VM via value", "native", "VM direct", "native"))
    for n in names:
        row = []
        for suf in ("", "_d"):
            f = n + suf
            vm = run([ymm, f + ".ymm"], cwd=src)
            cpp = os.path.join(scratch, f + ".cpp")
            e = subprocess.run([ymm, "--emit-cpp", os.path.join(src, f + ".ymm"), "-o", cpp], capture_output=True, text=True)
            if not os.path.exists(cpp):
                nat = "EMIT FAIL " + (e.stdout + e.stderr)[:100].replace("\n", " ")
            else:
                exe, err = tc.compile_cpp(env, cpp, open(cpp).read())
                nat = run([exe], cwd=src) if exe else "BUILD FAIL " + err
            row += [short(vm), short(nat) + ("" if short(vm) == short(nat) else "  <<<")]
        print("%-24s %-18s %-18s %-18s %-18s" % ((n,) + tuple(row)), flush=True)

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
if __name__ == "__main__":
    main()
