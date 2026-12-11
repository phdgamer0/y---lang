#!/usr/bin/env python3
"""Folding stress generator (seeded): programs whose output must not depend on compile-time evaluation.

usage: fold_fuzz.py --ymm build/release/ymm [--asan build/asan/ymm] [--seed 1] [--count 200] [-j 4] [--out build/foldfuzz]
Each program is run on: the release VM, the release VM with YMM_NO_FOLD=1, from a .ymc (compiled with and
without folding), and (with --asan) the sanitizer build. Any difference in stdout / exit status, crash or
sanitizer report is a bug (a fold changed what the program prints).
The programs mix: `let const` globals and locals (later shadowed by parameters, locals and inner blocks),
folded functions that print / read a global that changes / throw / recurse / have defaults / are cached /
return containers, `@` of a const (a write must raise ConstError), loops whose bodies call functions or
change lists, dicts and globals, enums, switch on consts.
"""
import argparse, concurrent.futures as cf, os, random, shutil, sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import vm_modes

PRELUDE = """let G = 1
let log = []
let GL = [1, 2]
define class Color: inherits Enum: {
   #public:
      let RED = 1
      let GREEN
      let BLUE = 10
   #private:
   #protected:
}
define function pure(x, y = 2): { return x * 3 + y }
define function readg(x): { return x + G }
define function bumpg(x): { G += x  return G }
define function pr(x): { println("pr", x)  return x }
define function thr(x): {
   if x > 2: { throw ValueError, "big" }
   return x
}
define function fact(n): {
   if n <= 1: { return 1 }
   return n * fact(n - 1)
}
define function mk(n): { return [n, n + 1] }
define function mkd(n): { return {"a": n} }
define function holds(n): { let z = n  return [@z] }
define cached function cf(n): {
   println("cf", n)
   return n * 2
}
define function logit(x): { log.append(x)  return x }
define function sh(G): { return G + 1 }
"""

PURE = ["pure(%d)", "pure(%d, 5)", "fact(%d)", "readg(%d)", "bumpg(%d)", "pr(%d)", "thr(%d)", "cf(%d)", "logit(%d)", "sh(%d)"]


class Gen:
    def __init__(self, seed):
        self.r = random.Random(seed)
        self.out = []
        self.ind = 1
        self.n = 0
        self.consts = []  # names of const locals in scope (value known to be an int)

    def e(self, s):
        self.out.append("   " * self.ind + s)

    def ch(self, xs):
        return self.r.choice(xs)

    def num(self):
        return str(self.r.randint(0, 6))

    def expr(self, d=0):
        k = self.r.randint(0, 7)
        names = self.consts + ["C0", "C1", "G", "Color.RED", "Color.BLUE"]
        if k == 0 or d > 2:
            return self.num()
        if k == 1:
            return self.ch(names)
        if k == 2:
            return "(%s %s %s)" % (self.expr(d + 1), self.ch(["+", "-", "*", "//"]).replace("//", "+"), self.expr(d + 1))
        if k == 3:
            return self.ch(PURE) % self.r.randint(0, 5)
        if k == 4:
            return (self.ch(PURE) % 3).replace("3", self.ch(names), 1) if False else self.ch(PURE).replace("%d", self.ch(names))
        if k == 5:
            return "(%s < %s)" % (self.expr(d + 1), self.expr(d + 1))
        if k == 6:
            return "(%s and %s)" % (self.expr(d + 1), self.expr(d + 1))
        return "(%s or %s)" % (self.expr(d + 1), self.expr(d + 1))

    def stmt(self, depth=0):
        k = self.r.randint(0, 16)
        self.n += 1
        n = self.n
        if k <= 2:
            self.e("try: {")
            self.ind += 1
            self.e("let const k%d = %s" % (n, self.expr()))
            self.consts.append("k%d" % n)
            self.e("println(\"k%d\", k%d)" % (n, n))
            self.ind -= 1
            self.e("} catch Error do: { println(\"E%d\") }" % n)
            self.consts = [c for c in self.consts if c != "k%d" % n]
        elif k == 3:
            self.e("let v%d = %s" % (n, self.expr()))
            self.e("println(\"v%d\", v%d, G)" % (n, n))
        elif k == 4:  # a loop that calls functions / changes globals and collections
            body = self.ch(["total += %s" % self.expr(), "G += 1", "GL.append(i)", "total += logit(i)", "total += pr(i)", "total += cf(i % 2)"])
            body2 = self.ch(["total += 1", "if total > 6: { break }", "GL.append(total)", "d[i] = total", "total = total * 2"])
            self.e("let total%d = 0" % n)
            self.e("let d = {}")
            self.e("try: {")
            self.ind += 1
            self.e("let total = 0")
            self.e("for i in 0...%d do: {" % self.r.randint(1, 5))
            self.e("   %s" % body)
            self.e("   %s" % body2)
            self.e("}")
            self.e("println(\"loop%d\", total, G, GL, d, log)" % n)
            self.ind -= 1
            self.e("} catch Error do: { println(\"E%d\") }" % n)
        elif k == 5:  # while loop on a const-initialized counter
            self.e("try: {")
            self.ind += 1
            self.e("let const lim = %s" % self.num())
            self.e("let w = 0")
            self.e("let s = 0")
            self.e("while w < lim do: { w += 1\n s += %s }" % self.ch(["w", "G", "pure(w)", "logit(w)", "readg(w)"]))
            self.e("println(\"while%d\", w, s)" % n)
            self.ind -= 1
            self.e("} catch Error do: { println(\"E%d\") }" % n)
        elif k == 6:  # @ of a const must not be writable
            self.e("try: {")
            self.ind += 1
            self.e("let const c%d = %s" % (n, self.num()))
            self.e("let r%d = @c%d" % (n, n))
            self.e("r%d = 99" % n)
            self.e("println(\"wrote\", c%d)" % n)
            self.ind -= 1
            self.e("} catch ConstError then do: { println(\"ConstError%d\") } catch Error do: { println(\"E%d\") }" % (n, n))
        elif k == 7:  # shadowing a const global
            self.e("if true: {")
            self.ind += 1
            self.e("let C0 = %s" % self.expr())
            self.e("println(\"inner C0\", C0, pure(C0))")
            self.ind -= 1
            self.e("}")
            self.e("println(\"outer C0\", C0)")
        elif k == 8:  # a const holding a list/dict from a function
            self.e("try: {")
            self.ind += 1
            self.e("let const m%d = %s" % (n, self.ch(["mk(2)", "mkd(3)", "holds(4)", "[1, [2, 3]]", "<1, 2>"])))
            self.e("let cp = m%d" % n)
            self.e("println(\"cont%d\", m%d, cp)" % (n, n))
            self.e("cp = [0]")
            self.e("m%d.append(1)" % n)
            self.ind -= 1
            self.e("} catch ConstError then do: { println(\"ConstError%d\") } catch Error do: { println(\"E%d\") }" % (n, n))
        elif k == 9:  # a parameter hides a const global
            self.e("println(\"sh\", sh(%s), pure(C1))" % self.num())
        elif k == 10:  # switch on const / enum
            self.e("try: {")
            self.ind += 1
            self.e("let sv = %s" % self.ch(["Color.BLUE", "C0", "C1", "G", "Color.GREEN"]))
            self.e("switch sv: {")
            self.e("   case Color.RED then do: { println(\"red\")  break }")
            self.e("   case Color.GREEN then do: { println(\"green\")  break }")
            self.e("   case C0 then do: { println(\"c0\")  break }")
            self.e("   case 10 then do: { println(\"ten\")  break }")
            self.e("   default do: { println(\"other\")  break }")
            self.e("}")
            self.ind -= 1
            self.e("} catch Error do: { println(\"E%d\") }" % n)
        elif k == 11:  # nested loops with a const bound and a changing collection
            self.e("try: {")
            self.ind += 1
            self.e("let const nb = %s" % self.num())
            self.e("let acc = []")
            self.e("for i in 0...nb do: { for j in 0...2 do: {")
            self.e("   acc.append(i * 10 + j)")
            self.e("   if i > 2: { acc.pop() }")
            self.e("} }")
            self.e("println(\"nest%d\", acc)" % n)
            self.ind -= 1
            self.e("} catch Error do: { println(\"E%d\") }" % n)
        elif k == 12:  # a let const shadowed by a plain let of the same name later
            self.e("try: {")
            self.ind += 1
            self.e("let const z%d = %s" % (n, self.num()))
            self.e("println(z%d + 1)" % n)
            self.e("if true: {")
            self.e("   let z%d = G + 100" % n)
            self.e("   println(z%d)" % n)
            self.e("}")
            self.e("println(z%d)" % n)
            self.ind -= 1
            self.e("} catch Error do: { println(\"E%d\") }" % n)
        elif k == 13:  # global mutated between calls
            self.e("println(\"g\", readg(1))")
            self.e("G = G + %s" % self.num())
            self.e("println(\"g\", readg(1), G)")
        elif k == 14:  # function result as const used in loop bound
            self.e("try: {")
            self.ind += 1
            self.e("let const bound = %s" % self.ch(["pure(0)", "fact(3)", "readg(1)", "thr(1)", "thr(9)"]))
            self.e("let cnt = 0")
            self.e("for i in 0...bound do: { cnt += 1 }")
            self.e("println(\"bound%d\", bound, cnt)" % n)
            self.ind -= 1
            self.e("} catch Error do: { println(\"E%d\") }" % n)
        elif k == 15:  # ref to a loop-modified variable
            self.e("try: {")
            self.ind += 1
            self.e("let x = 0")
            self.e("let rx = @x")
            self.e("for i in 0...3 do: { x += i  rx += 1 }")
            self.e("println(\"rx\", x, rx)")
            self.ind -= 1
            self.e("} catch Error do: { println(\"E%d\") }" % n)
        else:
            self.e("try: {")
            self.ind += 1
            self.e("let const a%d = %s" % (n, self.expr()))
            self.e("let const b%d = a%d + %s" % (n, n, self.expr()))
            self.e("println(\"ab\", a%d, b%d)" % (n, n))
            self.ind -= 1
            self.e("} catch Error do: { println(\"E%d\") }" % n)

    def program(self):
        head = ["let const C0 = %d" % self.r.randint(0, 9), "let const C1 = C0 + %d" % self.r.randint(0, 9)]
        self.out.append("define function main(): {")
        for _ in range(self.r.randint(8, 24)):
            self.stmt()
        self.e("println(\"end\", G, GL, log)")
        self.out.append("}")
        return "\n".join(head) + "\n" + PRELUDE + "\n".join(self.out) + "\n"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--ymm", required=True)
    ap.add_argument("--asan")
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--count", type=int, default=100)
    ap.add_argument("-j", type=int, default=4)
    ap.add_argument("--out", default=os.path.join("build", "foldfuzz"))
    a = ap.parse_args()
    os.makedirs(os.path.join(a.out, "bad"), exist_ok=True)
    work = os.path.join("build", "vmwork")
    os.makedirs(work, exist_ok=True)
    progs = []
    for s in range(a.seed, a.seed + a.count):
        p = os.path.join(a.out, "g%d.ymm" % s)
        open(p, "w").write(Gen(s).program())
        progs.append(p)
    ymm = os.path.abspath(a.ymm)
    asan = os.path.abspath(a.asan) if a.asan else None

    def go(p):
        res = {}
        for m, v in vm_modes.one(ymm, p, ["run", "nofold", "ymc", "nofold_ymc"], work)[1].items():
            res["rel_" + m] = v
        if asan:
            for m, v in vm_modes.one(asan, p, ["run"], work)[1].items():
                res["asan_" + m] = v
        return p, res

    bad, nd = [], 0
    with cf.ThreadPoolExecutor(a.j) as ex:
        for p, res in ex.map(go, progs):
            why = []
            for m, v in res.items():
                if v["san"]:
                    why.append("sanitizer:" + m)
                if isinstance(v["rc"], int) and (v["rc"] < 0 or v["rc"] >= 128):
                    why.append("crash:%s:%s" % (m, v["rc"]))
                if str(v["rc"]).startswith("compile-fail") and m != "rel_ymc":
                    why.append("compile-fail:" + m)
            keys = {m: vm_modes.key(v) for m, v in res.items()}
            if len(set(keys.values())) > 1:
                base = keys["rel_nofold"]
                why.append("differs:" + ",".join(m for m in keys if keys[m] != base))
                nd += 1
            if why:
                bad.append((p, why))
                shutil.copy(p, os.path.join(a.out, "bad"))
    print("programs: %d  (modes: rel run/nofold/ymc/nofold_ymc%s)  differing: %d" % (len(progs), ", asan run" if asan else "", nd))
    for p, why in bad:
        print("  BAD", p, why)
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
