#!/usr/bin/env python3
"""Reference stress generator for the VM (seeded, reproducible).

usage: ref_fuzz.py --ymm build/release/ymm [--asan build/asan/ymm] [--seed 1] [--count 200] [-j 4]
                   [--out build/fuzz] [--native] [--keep]
Writes <out>/f<seed>.ymm for seeds seed..seed+count-1 and runs each one:
  release run, release run from .ymc, release with YMM_NO_FOLD=1, and (with --asan) the ASan/UBSan build
  from source and from .ymc. Any crash (signal), sanitizer report, or difference of stdout/exit status
  between the runs is a bug. Programs that differ are kept in <out>/bad/. With --native the programs
  are also compared with the old native backend (scripts/transpile_check.py), differences are only listed.
The programs take `@` of locals, globals, parameters, list elements, dict entries, fields, vector
elements and other references, keep them in lists, dicts and fields, and then end blocks, loop
iterations, calls, try/finally, change or empty the collections, `delete` names, and drop objects
that have destructors. Every risky statement sits in try/catch so the program goes on.
"""
import argparse, concurrent.futures as cf, json, os, random, shutil, subprocess, sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import vm_modes

PRELUDE = """let sink = []
let refs = []
let G0 = 5
let GL = [1, 2, 3]
let GD = {"a": 1, "b": 2}
define class Box: {
   #public:
      define function __construct__(v): { let self.v = v  let self.items = [v, 2]  let self.d = {"k": v} }
      define function __destruct__(): { sink.append("d")  refs.append(@sink) }
      define function bump(): { self.v = self.v + 1 }
      define function mine(): { return [@self.v, @self.items] }
   #private:
   #protected:
}
define function keep(@x): { refs.append(@x) }
define function bump(@x): { x = x + 1 }
define function put(@x, y): { x = y }
define function mk(n): { let loc = n  let l = [@loc, n]  return l }
define function mk2(n): { let loc = [n, n]  return [@loc[0], @loc]  }
define function rec(n, @acc): {
   let t = n * 2
   acc.append(@t)
   if n > 0: { rec(n - 1, @acc) }
   return n
}
define function thrower(@x): {
   let t = 1
   x.append(@t)
   throw ValueError, "boom"
}
define function fin(@x): {
   let t = 3
   try: {
      x.append(@t)
      return 1
   } finally do: { x.append(@t) }
}
define function churn(n): {
   let i = 0
   while i < n do: {
      let t = [i]
      i += 1
   }
}
define function grow(@l): {
   let k = 0
   while k < 3 do: {
      let t = k
      l.append(@t)
      k += 1
   }
   return 0
}
"""

NAMES_I = ["a", "b"]
NAMES_L = ["L0", "L1"]
NAMES_D = ["D0"]
NAMES_V = ["V0"]
NAMES_O = ["O0", "O1"]


class Gen:
    def __init__(self, seed):
        self.r = random.Random(seed)
        self.n = 0
        self.out = []
        self.ind = 1
        self.dead = set()

    def emit(self, s):
        self.out.append("   " * self.ind + s)

    def fresh(self, p):
        self.n += 1
        return "%s%d" % (p, self.n)

    def ch(self, xs):
        return self.r.choice(xs)

    # a thing one can take @ of
    def target(self):
        k = self.r.randint(0, 11)
        if k <= 1:
            return self.ch(NAMES_I)
        if k == 2:
            return "G0"
        if k == 3:
            return "GL[%d]" % self.r.randint(-1, 3)
        if k <= 5:
            return "%s[%d]" % (self.ch(NAMES_L), self.r.randint(-1, 3))
        if k == 6:
            return "%s[\"%s\"]" % (self.ch(NAMES_D + ["GD"]), self.ch(["a", "b", "k"]))
        if k == 7:
            return "%s.v" % self.ch(NAMES_O)
        if k == 8:
            return "%s.items[%d]" % (self.ch(NAMES_O), self.r.randint(0, 2))
        if k == 9:
            return "%s[%d]" % (self.ch(NAMES_V), self.r.randint(0, 3))
        if k == 10:
            return "refs[%d]" % self.r.randint(-1, 5)
        return self.ch(NAMES_L)

    def val(self):
        return self.ch(["1", "7", "\"s\"", "[1]", "None", "G0", "a + 1", "{\"k\": 1}", "<4, 5>"])

    def mutation(self):
        L = self.ch(NAMES_L)
        D = self.ch(NAMES_D + ["GD"])
        k = self.r.randint(0, 27)
        c = [
            "%s.pop()" % L, "%s.pop(0)" % L, "%s.clear()" % L, "%s.insert(0, %s)" % (L, self.val()), "%s.sort()" % L,
            "%s.reverse()" % L, "%s += [4, 5]" % L, "%s.append(%s)" % (L, self.val()), "%s = [9, 8, 7]" % L,
            "%s.pop(\"a\")" % D, "%s.clear()" % D, "%s[\"new\"] = 1" % D, "delete %s[\"b\"]" % D, "delete %s[0]" % L,
            "%s = {\"a\": 0, \"b\": 0}" % D, "%s[\"a\"] = %s" % (D, self.val()),
            "%s = None" % self.ch(NAMES_O), "%s = Box(%d)" % (self.ch(NAMES_O), self.r.randint(1, 9)),
            "delete %s" % self.ch(NAMES_O), "delete %s" % self.ch(NAMES_I), "%s = %s" % (self.ch(NAMES_I), self.val()),
            "%s[%d] = %s" % (self.ch(NAMES_V), self.r.randint(0, 2), self.val()), "%s.bump()" % self.ch(NAMES_O),
            "%s.items = []" % self.ch(NAMES_O), "GL.clear()", "GL.append(0)", "refs.clear()", "%s.d.clear()" % self.ch(NAMES_O),
        ]
        return c[k % len(c)]

    def shrink(self):  # inside a loop over a list a growing change would never end
        L = self.ch(NAMES_L)
        return self.ch(["%s.pop()" % L, "%s.pop(0)" % L, "%s.clear()" % L, "%s.sort()" % L, "%s.reverse()" % L, "delete %s[0]" % L,
                        "%s.d.clear()" % self.ch(NAMES_O), "GD.clear()"])

    def reader(self, rname):
        k = self.r.randint(0, 3)
        if k == 0:
            return "println(%s)" % rname
        if k == 1:
            return "%s = %s" % (rname, self.val())
        if k == 2:
            return "bump(@%s)" % rname
        return "println(%s, %s)" % (rname, self.ch(NAMES_L))

    def dump(self):
        for n in NAMES_L + NAMES_D + NAMES_V + ["refs", "GL", "GD", "G0", "sink"]:
            self.emit("try: { println(\"%s\", %s) } catch Error do: { println(\"E-%s\") }" % (n, n, n))
        for n in NAMES_I + NAMES_O:
            self.emit("try: { println(\"%s\", %s) } catch Error do: { println(\"E-%s\") }" % (n, n if n[0] != "O" else n + ".v", n))

    def try_open(self):
        self.emit("try: {")
        self.ind += 1

    def try_close(self):
        self.ind -= 1
        self.emit("} catch Error do: { println(\"E\") }")

    def stmt(self, depth=0):
        k = self.r.randint(0, 25)
        if k <= 3:  # take a ref, change things, use it
            self.try_open()
            rn = self.fresh("r")
            self.emit("let %s = @%s" % (rn, self.target()))
            for _ in range(self.r.randint(0, 3)):
                self.emit(self.mutation())
            for _ in range(self.r.randint(1, 2)):
                self.emit(self.reader(rn))
            self.emit("println(%s)" % self.ch(NAMES_L + NAMES_D + ["GL", "GD", "a", "b"]))
            self.try_close()
        elif k == 4:  # keep refs in containers
            self.try_open()
            c = self.r.randint(0, 5)
            t = self.target()
            if c == 0:
                self.emit("%s.append(@%s)" % (self.ch(NAMES_L + ["refs", "GL"]), t))
            elif c == 1:
                self.emit("%s[\"r%d\"] = @%s" % (self.ch(NAMES_D + ["GD"]), self.n, t))
            elif c == 2:
                self.emit("%s.items = [@%s, @%s]" % (self.ch(NAMES_O), t, self.target()))
            elif c == 3:
                self.emit("%s[0] = @%s" % (self.ch(NAMES_L), t))
            elif c == 4:
                self.emit("let rr = [@%s, @%s, [@%s]]" % (t, self.target(), self.target()))
                self.emit("refs.append(rr)")
            else:
                self.emit("%s = @%s" % (self.ch(NAMES_L), t))
            self.try_close()
        elif k == 5:  # block ends
            self.emit("if true: {")
            self.ind += 1
            t = self.fresh("t")
            self.emit("let %s = %s" % (t, self.val()))
            self.emit("let %sl = [1, 2]" % t)
            c = self.r.randint(0, 3)
            if c == 0:
                self.emit("%s.append(@%s)" % (self.ch(NAMES_L + ["refs"]), t))
            elif c == 1:
                self.emit("refs.append(@%sl[0])" % t)
            elif c == 2:
                self.emit("%s[\"%s\"] = @%s" % (self.ch(NAMES_D), t, t))
            else:
                self.emit("%s.items = [@%s, @%sl]" % (self.ch(NAMES_O), t, t))
            self.ind -= 1
            self.emit("}")
            self.emit("let after = [7, 7]")
            self.emit("println(refs)")
            self.emit("println(%s)" % self.ch(NAMES_L))
        elif k == 6:  # loops
            self.try_open()
            c = self.r.randint(0, 4)
            L = self.ch(NAMES_L)
            if c == 0:
                self.emit("for k in 0...3 do: { let t = k * 2  %s.append(@t)  refs.append(@t) }" % L)
            elif c == 1:
                self.emit("for @e in %s do: {" % L)
                self.emit("   e = e + 1")
                self.emit("   if e > 5: { %s }" % self.shrink())
                self.emit("}")
            elif c == 2:
                self.emit("for e in %s do: { refs.append(@e)  %s }" % (L, self.shrink()))
            elif c == 3:
                self.emit("let w = 0")
                self.emit("while w < 3 do: { let t = [w]  refs.append(@t[0])  w += 1 }")
            else:
                self.emit("for k, v in %s do: { refs.append(@v)  %s.clear() }" % (self.ch(NAMES_D), self.ch(NAMES_D)))
            self.try_close()
        elif k == 7:  # calls
            self.try_open()
            c = self.r.randint(0, 8)
            if c == 0:
                self.emit("keep(@%s)" % self.target())
            elif c == 1:
                self.emit("bump(@%s)" % self.target())
            elif c == 2:
                self.emit("let m = mk(3)")
                self.emit("refs.append(m)")
                self.emit("println(m)")
            elif c == 3:
                self.emit("let m = mk2(4)")
                self.emit("println(m)")
                self.emit("%s.append(m)" % self.ch(NAMES_L))
            elif c == 4:
                self.emit("rec(3, @%s)" % self.ch(NAMES_L + ["refs"]))
            elif c == 5:
                self.emit("fin(@%s)" % self.ch(NAMES_L + ["refs"]))
            elif c == 6:
                self.emit("grow(@%s)" % self.ch(NAMES_L + ["refs"]))
            elif c == 7:
                self.emit("put(@%s, %s)" % (self.target(), self.val()))
            else:
                self.emit("let m = %s.mine()" % self.ch(NAMES_O))
                self.emit("refs.append(m)")
                self.emit("%s = None" % self.ch(NAMES_O))
            self.try_close()
        elif k == 8:  # exceptions
            self.try_open()
            self.emit("try: {")
            self.ind += 1
            self.emit("let q = [1]")
            self.emit("let rq = @q[0]")
            self.emit("%s.append(@rq)" % self.ch(NAMES_L + ["refs"]))
            if self.r.random() < 0.5:
                self.emit("thrower(@%s)" % self.ch(NAMES_L + ["refs"]))
            else:
                self.emit("throw ValueError, \"x\"")
            self.ind -= 1
            self.emit("} catch ValueError do: { println(\"caught\", refs)  refs.append(@sink) } finally do: { println(\"fin\") }")
            self.try_close()
        elif k == 9:  # lambdas
            self.try_open()
            f = self.fresh("F")
            c = self.r.randint(0, 2)
            if c == 0:
                self.emit("let %s = define lambda function(@z): { z = z * 2 }" % f)
                self.emit("%s(@%s)" % (f, self.target()))
            elif c == 1:
                self.emit("let %s = define lambda function(@z): { let loc = 1  refs.append(@loc)  refs.append(@z) }" % f)
                self.emit("%s(@%s)" % (f, self.target()))
            else:
                self.emit("let %s = define lambda function(z): { let w = z  return [@w] }" % f)
                self.emit("refs.append(%s(%s))" % (f, self.val()))
            self.try_close()
        elif k == 10:  # ref to ref chains
            self.try_open()
            self.emit("let ra = @%s" % self.target())
            self.emit("let rb = @ra")
            self.emit("let rc = @rb")
            self.emit("refs.append(@rc)")
            self.emit(self.mutation())
            self.emit("rc = %s" % self.val())
            self.emit("println(ra, rb, rc, refs)")
            self.try_close()
        elif k == 11:  # destructors
            self.try_open()
            o = self.ch(NAMES_O)
            self.emit("refs.append(@%s.v)" % o)
            self.emit("refs.append(@%s.items)" % o)
            self.emit("refs.append(@%s)" % o)
            self.emit(self.ch(["%s = None" % o, "delete %s" % o, "%s = Box(%d)" % (o, self.r.randint(1, 9))]))
            self.emit("println(sink, refs)")
            self.try_close()
        elif k == 12:  # aliases and copies
            self.try_open()
            c = self.r.randint(0, 2)
            A, B = self.ch(NAMES_L), self.ch(NAMES_L)
            if c == 0:
                self.emit("let al = %s" % A)
                self.emit("refs.append(@al[0])")
                self.emit(self.mutation())
                self.emit("println(al, refs)")
            elif c == 1:
                self.emit("let cp = $%s" % A)
                self.emit("refs.append(@cp[0])")
                self.emit("%s.clear()" % A)
                self.emit("println(cp, refs)")
            else:
                self.emit("%s = [@%s, @%s]" % (B, self.target(), self.target()))
            self.try_close()
        elif k == 13 and depth < 2:  # nested block with loops and refs through iterations
            self.emit("for it in 0...2 do: {")
            self.ind += 1
            for _ in range(self.r.randint(1, 3)):
                self.stmt(depth + 1)
            self.ind -= 1
            self.emit("}")
        elif k == 14:
            self.try_open()
            self.emit(self.mutation())
            self.emit(self.mutation())
            self.emit("println(refs)")
            self.try_close()
        elif k == 15:  # element refs, then the container is changed in place
            self.try_open()
            L = self.ch(NAMES_L)
            self.emit("let e0 = @%s[0]" % L)
            self.emit("let e1 = @%s[-1]" % L)
            self.emit("refs.append(@e0)")
            self.emit(self.ch(["%s.sort()" % L, "%s.pop()" % L, "%s += [1, 2]" % L, "%s.clear()" % L, "%s.insert(1, 5)" % L]))
            self.emit("e0 = 100  e1 = 200")
            self.emit("println(e0, e1, %s)" % L)
            self.try_close()
        elif k == 16:
            self.try_open()
            self.emit("let vv = @%s[1]" % self.ch(NAMES_V))
            self.emit("%s = <1, 2>" % self.ch(NAMES_V))
            self.emit("vv = 9")
            self.emit("println(vv, %s)" % self.ch(NAMES_V))
            self.try_close()
        elif k == 17:  # catch ... as name: the error variable dies with the handler
            self.try_open()
            self.emit("try: { throw ValueError, \"x\" } catch ValueError as ex do: { refs.append(@ex)  let lc = 1  refs.append(@lc)  %s }" % self.mutation())
            self.emit("let nx = [5, 5]")
            self.emit("println(refs)")
            self.try_close()
        elif k == 18:  # switch cases and do-while bodies have their own locals
            self.try_open()
            self.emit("switch a: {")
            self.emit("   case 1 then do: { let sw = 5  refs.append(@sw)  %s  break }" % self.mutation())
            self.emit("   default do: { let sd = 6  refs.append(@sd)  break }")
            self.emit("}")
            self.emit("let dw = 0")
            self.emit("do: { let dl = dw  refs.append(@dl)  dw += 1 } while dw < 2")
            self.emit("let after2 = [1, 1]")
            self.emit("println(refs)")
            self.try_close()
        elif k == 19:  # loops with break/continue/return paths keeping refs to the loop variable
            self.try_open()
            self.emit("for q in 0...4 do: {")
            self.emit("   let ql = q * 3")
            self.emit("   if q == 1: { refs.append(@q)  continue }")
            self.emit("   if q == 3: { refs.append(@ql)  break }")
            self.emit("   %s.append(@ql)" % self.ch(NAMES_L))
            self.emit("}")
            self.emit("let after3 = [2, 2]")
            self.emit("println(refs)")
            self.try_close()
        elif k == 20:  # nested function and cached function
            self.try_open()
            self.emit("define function inner(@x): { let il = 4  x.append(@il)  return [@il] }")
            self.emit("refs.append(inner(@%s))" % self.ch(NAMES_L + ["refs"]))
            self.emit("println(refs)")
            self.try_close()
        elif k == 21:  # refs as arguments of calls that mutate the very collection they point into
            self.try_open()
            L = self.ch(NAMES_L)
            self.emit("let ea = @%s[0]" % L)
            self.emit("grow(@%s)" % L)
            self.emit("put(@ea, 1)")
            self.emit("println(ea, %s)" % L)
            self.try_close()
        elif k == 22:  # parameters: a ref to a param stored away, then the call returns
            self.try_open()
            self.emit("define function pp(x, @y): { refs.append(@x)  refs.append(@y)  x = 5  y = 6  return @x }")
            self.emit("let pa = 1")
            self.emit("let pb = 2")
            self.emit("pp(pa, @pb)")
            self.emit("println(refs, pa, pb)")
            self.try_close()
        elif k == 23:  # garbage collections while references live in containers
            self.try_open()
            self.emit("refs.append(@%s)" % self.target())
            self.emit("churn(%d)" % self.ch([30000, 60000, 120000]))
            self.emit("println(refs, %s)" % self.ch(NAMES_L + NAMES_D + ["GL", "GD"]))
            self.try_close()
        elif k == 24:  # a dict / list built by a function and only reachable through a reference
            self.try_open()
            self.emit("define function mkc(): {")
            self.emit("   let d = {\"k\": Box(5), \"j\": [1]}")
            self.emit("   let l = [Box(6), [2]]")
            self.emit("   return [@d[\"k\"], @l[0], @d[\"j\"], @l[1]]")
            self.emit("}")
            self.emit("let held = mkc()")
            self.emit("churn(%d)" % self.ch([60000, 120000]))
            self.emit("println(held, sink)")
            self.try_close()
        elif k == 25:  # loops over temporaries while collections run
            self.try_open()
            self.emit("for e in mk(2) do: {")
            self.emit("   churn(60000)")
            self.emit("   refs.append(@e)")
            self.emit("}")
            self.emit("println(refs)")
            self.try_close()
        else:
            self.try_open()
            self.emit("println(%s)" % self.target())
            self.try_close()

    def program(self):
        o = [PRELUDE, "define function main(): {"]
        self.emit("let a = 1")
        self.emit("let b = 2")
        self.emit("let L0 = [1, 2, 3]")
        self.emit("let L1 = [4, 5]")
        self.emit("let D0 = {\"a\": 1, \"b\": 2, \"k\": 3}")
        self.emit("let V0 = <1, 2, 3>")
        self.emit("let O0 = Box(1)")
        self.emit("let O1 = Box(2)")
        for _ in range(self.r.randint(15, 45)):
            self.stmt()
        self.dump()
        o += self.out
        o.append("}")
        return "\n".join(o) + "\n"


def gen_file(out, seed):
    p = os.path.join(out, "f%d.ymm" % seed)
    with open(p, "w") as f:
        f.write(Gen(seed).program())
    return p


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--ymm", required=True)
    ap.add_argument("--asan")
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--count", type=int, default=100)
    ap.add_argument("-j", type=int, default=4)
    ap.add_argument("--out", default=os.path.join("build", "fuzz"))
    ap.add_argument("--native", action="store_true")
    a = ap.parse_args()
    os.makedirs(os.path.join(a.out, "bad"), exist_ok=True)
    os.makedirs(os.path.join("build", "vmwork"), exist_ok=True)
    progs = [gen_file(a.out, s) for s in range(a.seed, a.seed + a.count)]
    ymm = os.path.abspath(a.ymm)
    asan = os.path.abspath(a.asan) if a.asan else None
    work = os.path.join("build", "vmwork")

    def go(p):
        res = {}
        for m, v in vm_modes.one(ymm, p, ["run", "ymc", "nofold"], work)[1].items():
            res["rel_" + m] = v
        if asan:
            for m, v in vm_modes.one(asan, p, ["run", "ymc"], work)[1].items():
                res["asan_" + m] = v
        return p, res

    nsan = ncrash = ndiff = ndiff_det = nrun = 0
    bad = []
    with cf.ThreadPoolExecutor(a.j) as ex:
        for p, res in ex.map(go, progs):
            nrun += 1
            why = []
            for m, v in res.items():
                if v["san"]:
                    why.append("sanitizer:" + m)
                    nsan += 1
                if isinstance(v["rc"], int) and (v["rc"] < 0 or v["rc"] >= 128):
                    why.append("crash:%s:%s" % (m, v["rc"]))
                    ncrash += 1
                if v["rc"] == "timeout":
                    why.append("timeout:" + m)
            keys = {m: vm_modes.key(v) for m, v in res.items()}
            if len(set(keys.values())) > 1:
                base = keys["rel_run"]
                why.append("differs:" + ",".join(m for m in keys if keys[m] != base))
                ndiff += 1
            if why:
                bad.append((p, why))
                shutil.copy(p, os.path.join(a.out, "bad"))
    print("programs: %d  (modes: rel run/ymc/nofold%s)" % (nrun, ", asan run/ymc" if asan else ""))
    print("sanitizer reports: %d  crashes: %d  programs with differing output: %d" % (nsan, ncrash, ndiff))
    for p, why in bad:
        print("  BAD", p, why)
    if a.native:
        tc = os.path.join(os.path.dirname(os.path.abspath(__file__)), "transpile_check.py")
        sub = os.path.join(a.out, "native")
        shutil.rmtree(sub, ignore_errors=True)
        os.makedirs(sub)
        for p in progs[:40]:
            shutil.copy(p, sub)
        subprocess.run([sys.executable, tc, "--ymm", ymm, "-j", str(a.j), "--json", os.path.join(a.out, "native.json"), sub])
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
