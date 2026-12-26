#!/usr/bin/env python3
"""Lifetime oracle for references (seeded): a reference whose target is gone must read NoType, never another value.

usage: ref_oracle.py --ymm build/release/ymm [--asan build/asan/ymm] [--seed 1] [--count 100] [-j 4] [--out build/oracle]
Every program creates variables holding unique tags (1000, 1001, ...), takes `@` of them in many ways, ends the
target's life (function return, block end, loop iteration, exception unwinding, early return, recursion, lambda,
catch, switch, delete, pop / clear / remove of an element or dict entry), then runs code that puts new unique tags in
the same stack slots / list positions / dict keys, and finally prints each reference:
  `D<k> <value>`  must read NoType or raise ReferenceError (the target is dead)
  `L<k> <value>`  must read the tag of its target (the target is alive)
  `W<k> <value>`  a variable that must still hold its own tag after a write through a dead reference
Any other value is a bug (a reference that revives or reads another variable). Crashes and sanitizer reports are
bugs too. Programs run on the release VM and (with --asan) the sanitizer build, and from .ymc.
"""
import argparse, concurrent.futures as cf, os, random, re, shutil, sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import vm_modes

HEAD = """let dead = []
let deadk = []
let ambl = []
let ambt = []
let livet = []
let live = []
let tagc = 0
define function junk(): {
   let j0 = 9001
   let j1 = 9002
   let j2 = 9003
   let j3 = [9004]
   let j4 = 9005
   return j0 + j1 + j2 + j4
}
define function churn(n): {
   let i = 0
   while i < n do: {
      let t = [i]
      i += 1
   }
}
define function fl(): { return [1, 2, 3] }
define function junk2(a, b): {
   let k0 = 9101
   let k1 = 9102
   let k2 = 9103
   let k3 = 9104
   return a + b + k0 + k1 + k2 + k3
}
"""


class Gen:
    def __init__(self, seed):
        self.r = random.Random(seed)
        self.tag = 1000
        self.funcs = []   # top level function definitions
        self.body = []    # main statements
        self.checks = []  # (kind, idx, expected tag or None)
        self.nd = 0       # index into dead
        self.nl = 0

    def t(self):
        self.tag += 1
        return self.tag

    def dead(self, expr):
        """statement text registering a reference expression as expected-dead"""
        return "dead.append(%s)  deadk.append(%d)" % (expr, self.k)

    def amb(self, expr, tag):
        """a reference into a heap container whose variable died: the container may live on (the reference keeps it), so the
        element reads NoType or its own tag, nothing else"""
        return "ambl.append(%s)  ambt.append(%d)" % (expr, tag)

    def pollute(self):
        r = self.r
        k = r.randint(0, 3)
        if k == 0:
            return ["junk()"]
        if k == 1:
            return ["junk2(%d, %d)" % (self.t(), self.t())]
        if k == 2:
            return ["if true: {", "   let p0 = %d" % self.t(), "   let p1 = %d" % self.t(), "   let p2 = [%d]" % self.t(), "   let p3 = %d" % self.t(), "}"]
        return ["for pi in 0...2 do: {", "   let p0 = %d" % self.t(), "   let p1 = %d" % self.t(), "}"]

    def one(self, n):
        r = self.r
        k = r.randint(0, 26)
        self.k = k
        v = self.t()
        f = "f%d" % n
        out = self.body
        if k == 0:  # function local
            self.funcs.append("define function %s(): {\n   let v = %d\n   let w = %d\n   %s\n   %s\n   return v\n}" % (f, v, self.t(), self.dead("@v"), self.dead("@w")))
            out.append("%s()" % f)
        elif k == 1:  # block local
            out += ["if true: {", "   let v = %d" % v, "   %s" % self.dead("@v"), "}"]
        elif k == 2:  # loop iterations
            out += ["for i in 0...2 do: {", "   let v = %d + i" % v, "   %s" % self.dead("@v"), "}"]
        elif k == 3:  # parameter
            self.funcs.append("define function %s(p, q): {\n   %s\n   %s\n}" % (f, self.dead("@p"), self.dead("@q")))
            out.append("%s(%d, %d)" % (f, v, self.t()))
        elif k == 4:  # exception unwinding
            self.funcs.append("define function %s(): {\n   let v = %d\n   %s\n   throw ValueError, \"x\"\n}" % (f, v, self.dead("@v")))
            out += ["try: { %s() } catch ValueError do: { println(\"c\") }" % f]
        elif k == 5:  # early return from a loop inside blocks
            self.funcs.append("define function %s(): {\n   for i in 0...3 do: {\n      let v = %d\n      %s\n      if i == 1: {\n         let u = %d\n         %s\n         return 1\n      }\n   }\n}" % (f, v, self.dead("@v"), self.t(), self.dead("@u")))
            out.append("%s()" % f)
        elif k == 6:  # recursion
            self.funcs.append("define function %s(n): {\n   let v = %d + n\n   %s\n   if n > 0: { %s(n - 1) }\n   return n\n}" % (f, v, self.dead("@v"), f))
            out.append("%s(3)" % f)
        elif k == 7:  # lambda
            out += ["let %s = define lambda function(): { let v = %d\n %s }" % (f, v, self.dead("@v")), "%s()" % f]
        elif k == 8:  # catch variable and its block
            out += ["try: { throw ValueError, \"x\" } catch ValueError as e do: {", "   let v = %d" % v, "   %s" % self.dead("@v"), "   %s" % self.dead("@e"), "}"]
        elif k == 9:  # switch case body
            out += ["switch %d: {" % v, "   case %d then do: {" % v, "      let v = %d" % self.t(), "      %s" % self.dead("@v"), "      break", "   }", "   default do: { break }", "}"]
        elif k == 10:  # list elements removed
            L = "L%d" % n
            c = r.choice(["%s.pop()", "%s.clear()", "delete %s[2]", "%s.pop(2)"])
            out += ["let %s = [%d, %d, %d]" % (L, v, self.t(), self.t()), self.dead("@%s[2]" % L), c % L if "delete" not in c else c % L,
                    "%s.append(%d)" % (L, self.t()), "%s.append(%d)" % (L, self.t()), "%s.append(%d)" % (L, self.t())]
        elif k == 11:  # dict entry removed
            D = "D%d" % n
            c = r.choice(["%s.pop(\"k\")", "%s.clear()", "delete %s[\"k\"]"])
            out += ["let %s = {\"k\": %d, \"o\": %d}" % (D, v, self.t()), self.dead("@%s[\"k\"]" % D), c % D, "%s[\"k\"] = %d" % (D, self.t())]
        elif k == 12:  # deleted variable
            x = "x%d" % n
            out += ["let %s = %d" % (x, v), self.dead("@%s" % x), "delete %s" % x, "let y%d = %d" % (n, self.t()), "let z%d = [%d]" % (n, self.t())]
        elif k == 13:  # reference stored in a returned list
            self.funcs.append("define function %s(): {\n   let v = %d\n   return [@v, [@v]]\n}" % (f, v))
            out += ["let m%d = %s()" % (n, f), self.dead("m%d[0]" % n), self.dead("m%d[1][0]" % n)]
        elif k == 14:  # ref to ref
            self.funcs.append("define function %s(): {\n   let v = %d\n   let a = @v\n   let b = @a\n   %s\n}" % (f, v, self.dead("@b")))
            out.append("%s()" % f)
        elif k == 15:  # live reference through a parameter: must stay alive
            out += ["let live%d = %d" % (n, v), "live.append(@live%d)  livet.append(%d)" % (n, v)]
        elif k == 16:  # a write through a reference to a removed element / entry is a ReferenceError and changes nothing
            w = self.t()
            if r.random() < 0.5:
                L = "L%d" % n
                out += ["let %s = [%d, %d, %d]" % (L, v, self.t(), self.t()), "let q%d = @%s[2]" % (n, L), "%s.%s" % (L, r.choice(["pop()", "clear()", "pop(2)"])),
                        "try: { q%d = %d } catch ReferenceError as e do: {}" % (n, w), "%s.append(%d)" % (L, self.t()), "%s.append(%d)" % (L, self.t()), "%s.append(%d)" % (L, self.t())]
                self.checks.append(("W", L, w))
            else:
                D = "D%d" % n
                out += ["let %s = {\"k\": %d, \"o\": %d}" % (D, v, self.t()), "let q%d = @%s[\"k\"]" % (n, D), "%s.%s" % (D, r.choice(["pop(\"k\")", "clear()"])),
                        "try: { q%d = %d } catch ReferenceError as e do: {}" % (n, w), "%s[\"k\"] = %d" % (D, self.t())]
                self.checks.append(("W", D, w))
        elif k == 17:  # while loop local and break
            out += ["let w%d = 0" % n, "while w%d < 3 do: {" % n, "   let v = %d + w%d" % (v, n), "   %s" % self.dead("@v"), "   w%d += 1" % n, "   if w%d === 2: { break }" % n, "}"]
        elif k == 18:  # nested blocks
            out += ["if true: {", "   let a = %d" % v, "   if true: {", "      let b = %d" % self.t(), "      %s" % self.dead("@b"), "   }", "   %s" % self.dead("@a"), "}"]
        elif k == 19:  # ref to a local stored in a field of an object that outlives it
            out += ["let o%d = Holder()" % n, "if true: {", "   let v = %d" % v, "   o%d.slot = @v" % n, "}"]
            out.append(self.dead("o%d.slot" % n))
        elif k == 20:  # ref stored in a dict
            out += ["let hd%d = {}" % n, "if true: {", "   let v = %d" % v, "   hd%d[\"r\"] = @v" % n, "}"]
            out.append(self.dead("hd%d[\"r\"]" % n))
        elif k == 21:  # try/finally with return
            self.funcs.append("define function %s(): {\n   let v = %d\n   try: {\n      %s\n      return 1\n   } finally do: {\n      let u = %d\n      %s\n   }\n}" % (f, v, self.dead("@v"), self.t(), self.dead("@u")))
            out.append("%s()" % f)
        elif k == 22:  # function returning after taking a ref to a list element of a local list
            self.funcs.append("define function %s(): {\n   let l = [%d, %d]\n   %s\n   %s\n}" % (f, v, self.t(), self.amb("@l[0]", v), self.dead("@l")))
            out.append("%s()" % f)
        elif k == 23:  # do-while body local
            out += ["let d%d = 0" % n, "do: {", "   let v = %d" % v, "   %s" % self.dead("@v"), "   d%d += 1" % n, "} while d%d < 2" % n]
        elif k == 25:  # a reference does not keep its container alive (ruling 4 of 2026-12-14): NoType or the tag
            self.funcs.append("define function %s(): {\n   let d = {\"k\": %d}\n   let l = [%d, [%d]]\n   return [@d[\"k\"], @l[0], @l[1][0]]\n}" % (f, v, self.t(), self.t()))
            t2, t3 = self.tag - 1, self.tag
            out += ["let hold%d = %s()" % (n, f), "churn(60000)",
                    "ambl.append(hold%d[0])  ambt.append(%d)" % (n, v), "ambl.append(hold%d[1])  ambt.append(%d)" % (n, t2), "ambl.append(hold%d[2])  ambt.append(%d)" % (n, t3)]
        elif k == 26:  # folded call results (containers) must survive too
            out += ["churn(60000)", "let fc%d = fl()" % n, "live.append(fc%d[0])  livet.append(1)" % n, "churn(60000)", "live.append(fl()[2])  livet.append(3)"]
        else:  # method local
            out += ["let o%d = Holder()" % n, "o%d.meth()" % n]
            out.append(self.dead("o%d.last" % n))
        out += self.pollute()

    def program(self):
        for n in range(self.r.randint(6, 18)):
            self.one(n)
        out = [HEAD, "define class Holder: {", "   #public:", "      define function __construct__(): { let self.slot = 0  let self.last = 0 }",
               "      define function meth(): { let m = %d  self.last = @m }" % self.t(), "   #private:", "   #protected:", "}"]
        out += self.funcs
        out.append("define function main(): {")
        out += ["   " + ln for ln in "\n".join(self.body).split("\n")]
        out.append("   junk()")
        out += ["   let ci = 0", "   while ci < length(dead) do: {", "      try: { println(\"D\", ci, dead[ci], deadk[ci]) } catch ReferenceError as e do: { println(\"D\", ci, \"NoType\", deadk[ci]) }", "      ci += 1", "   }",
                "   ci = 0", "   while ci < length(ambl) do: {", "      try: { println(\"A\", ci, ambl[ci], ambt[ci]) } catch ReferenceError as e do: { println(\"A\", ci, \"NoType\", ambt[ci]) }", "      ci += 1", "   }",
                "   ci = 0", "   while ci < length(live) do: {", "      println(\"L\", ci, live[ci], livet[ci])", "      ci += 1", "   }"]
        for kind, idx, tag in self.checks:
            if kind == "W":
                out.append("   println(\"W%s\", %s)" % (idx, idx))
            else:
                out.append("   println(\"K%s\", %s)" % (idx, idx))
        out.append("}")
        return "\n".join(out) + "\n"

    def expected(self):
        return self.checks


def check(gen, out):
    """returns a list of violations"""
    bad = []
    nd = 0
    for ln in out.split("\n"):
        m = re.match(r"^D (\d+) (.*) (\d+)$", ln)
        if m:
            nd += 1
            if m.group(2) != "NoType":
                bad.append("dead ref #%s reads %s (template %s)" % (m.group(1), m.group(2), m.group(3)))
        m = re.match(r"^A (\d+) (.*) (\d+)$", ln)
        if m and m.group(2) not in ("NoType", m.group(3)):
            bad.append("heap-element ref #%s reads %s (NoType or %s expected)" % (m.group(1), m.group(2), m.group(3)))
        m = re.match(r"^L (\d+) (.*) (\d+)$", ln)
        if m and m.group(2) != m.group(3):
            bad.append("live ref #%s reads %s, expected %s" % (m.group(1), m.group(2), m.group(3)))
    got = {}
    for ln in out.split("\n"):
        m = re.match(r"^([KW])(\S+) (.*)$", ln)
        if m:
            got[(m.group(1), m.group(2))] = m.group(3)
    for kind, idx, tag in gen.checks:
        key = (kind, str(idx))
        if key not in got:
            bad.append("missing %s%s" % (kind, idx))
            continue
        v = got[key]
        if kind == "W" and str(tag) in re.findall(r"\d+", v):
            bad.append("write through a dead reference reached %s: %s" % (idx, v))
        if kind == "K" and re.search(r"\b9\d\d\d\b", v):
            bad.append("K%s holds a junk value: %s" % (idx, v))
    if nd == 0 and "Program finished" in out:
        bad.append("no dead reference was printed")
    return bad


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--ymm", required=True)
    ap.add_argument("--asan")
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--count", type=int, default=100)
    ap.add_argument("-j", type=int, default=4)
    ap.add_argument("--out", default=os.path.join("build", "oracle"))
    a = ap.parse_args()
    os.makedirs(os.path.join(a.out, "bad"), exist_ok=True)
    work = os.path.join("build", "vmwork")
    os.makedirs(work, exist_ok=True)
    gens, progs = {}, []
    for s in range(a.seed, a.seed + a.count):
        g = Gen(s)
        p = os.path.join(a.out, "o%d.ymm" % s)
        open(p, "w").write(g.program())
        gens[p] = g
        progs.append(p)
    ymm = os.path.abspath(a.ymm)
    asan = os.path.abspath(a.asan) if a.asan else None

    def go(p):
        res = {}
        for m, v in vm_modes.one(ymm, p, ["run", "ymc", "nofold"], work)[1].items():
            res["rel_" + m] = v
        if asan:
            for m, v in vm_modes.one(asan, p, ["run"], work)[1].items():
                res["asan_" + m] = v
        return p, res

    nbad = nviol = 0
    with cf.ThreadPoolExecutor(a.j) as ex:
        for p, res in ex.map(go, progs):
            why = []
            for m, v in res.items():
                if v["san"]:
                    why.append("sanitizer:" + m)
                if isinstance(v["rc"], int) and (v["rc"] < 0 or v["rc"] >= 128):
                    why.append("crash:%s" % m)
                if str(v["rc"]).startswith("compile-fail"):
                    why.append("compile-fail:" + m)
                viol = check(gens[p], v["out"])
                if viol:
                    why.append("%s: %s" % (m, "; ".join(viol[:4])))
                    nviol += len(viol)
            keys = {m: vm_modes.key(v) for m, v in res.items()}
            if len(set(keys.values())) > 1:
                why.append("modes differ")
            if why:
                nbad += 1
                print("BAD", p, why)
                shutil.copy(p, os.path.join(a.out, "bad"))
    print("programs: %d  with a problem: %d  (violations: %d)" % (len(progs), nbad, nviol))
    return 1 if nbad else 0


if __name__ == "__main__":
    sys.exit(main())
