#!/usr/bin/env python3
"""turn_check.py: a value that is read, copied or computed next to a call that changes what it came from (`f(o.n, o.bump())`, `f($xs, cut(@xs))`, `(k, next(@k))`),
in every place two operands can stand: the native program must print what the VM prints. C++ leaves the order of the arguments of a call open, the VM goes left to right.

    scripts/turn_check.py --ymm build/inst/ymm [-j N] [--out DIR] [--why N]

Each case is a small function. A case that the strict native backend refuses is counted, not built; the others are built 16 to a program."""
import argparse, os, re, shutil, subprocess, sys, tempfile
from concurrent.futures import ThreadPoolExecutor

HEAD = '''#mode=strict
define class Box: {
   #public:
      define function __construct__() -> object: {
         let self.xs: list[int] = [1, 2, 3, 4, 5, 6, 7, 8]
         let self.n: int = 5
         let self.s: str = "abc"
      }
      define function bump() -> int: { self.n += 1 self.s += "q" self.xs.pop() return self.n }
      define function both(const v: int, const t: str, const n: int) -> None: { println("both", v, t, n) }
      define function inside() -> None: {
         self.both(self.n, self.s, self.bump())
         self.both(self.n + 1, self.s + "!", self.bump())
         let const t: tuple[int, int] = (self.n, self.bump())
         println(t, self.n + self.bump() * 100, self.bump() * 100 + self.n)
         println(two(self.n, self.bump()), length(self.xs))
      }
   #protected:
   #private:
}
define class Use: {
   #public:
      define function __construct__() -> object: { let self.z: int = 0 }
%(methods)s
   #protected:
   #private:
}
define function two(const v: int, const n: int) -> int: { return v * 1000 + n }
define function wl(@x: list[int]) -> int: { x.pop() x[0] += 1 return length(x) }
define function wg(@x: list[list[int]]) -> int: { x[0].pop() return length(x[0]) }
define function wt(@x: list[str]) -> int: { x[0] = "new" x.append("k") return length(x) }
define function wd(@x: dict[str, int]) -> int: { x["z"] = 9 x["a"] = 7 return length(x) }
define function wse(@x: set[int]) -> int: { x.add(99) return length(x) }
define function ws(@x: str) -> int: { x += "zz" return length(x) }
define function wi(@x: int) -> int: { x += 7 return x }
define function wf(@x: float) -> int: { x += 7.5 return int(x) }
define function wb(@x: bytes) -> int: { x.append(7u8) return length(x) }
define function wu(@x: int | str) -> int: { x = 70 return 3 }
define function wo(b: Box) -> int: { return b.bump() }
%(funcs)s
'''
INIT = {
 "l": ("let a: list[int] = [1, 2, 3, 4]", "list[int]", "wl(@a)"),
 "g": ("let a: list[list[int]] = [[1, 2, 3], [4]]", "list[list[int]]", "wg(@a)"),
 "t": ("let a: list[str] = [\"p\", \"q\"]", "list[str]", "wt(@a)"),
 "d": ("let a: dict[str, int] = {\"a\": 1, \"b\": 2}", "dict[str, int]", "wd(@a)"),
 "se": ("let a: set[int] = {1, 2}", "set[int]", "wse(@a)"),
 "s": ("let a: str = \"ab\"", "str", "ws(@a)"),
 "i": ("let a: int = 5", "int", "wi(@a)"),
 "f": ("let a: float = 1.5", "float", "wf(@a)"),
 "b": ("let a: bytes = bytes([1, 2, 3])", "bytes", "wb(@a)"),
 "u": ("let a: int | str = \"u\"", "int | str", "wu(@a)"),
 "o": ("let a: Box = Box()", "Box", "wo(a)"),
}
# (value expression, its type)
VALS = {
 "l": [("a", None), ("$a", None), ("a + [9]", None), ("[8] + a", None), ("a[0:2]", None), ("a * 2", None), ("a[0]", "int"), ("-a[0]", "int"), ("a[0] + 1", "int"), ("length(a)", "int"), ("[x * 2 for x in a]", None), ("sorted(a)", None), ("string(a)", "str"), ("f\"{a}\"", "str"), ("[a[0], a[1]]", None), ("a if length(a) > 2 else [0]", None), ("$a if length(a) > 2 else [0]", None), ("a[1] > 2", "bool"), ("3 is in a", "bool"), ("a === [1, 2, 3, 4]", "bool"), ("a.copy()", None), ("sum(a)", "int")],
 "g": [("a", None), ("$a", None), ("a[0]", "list[int]"), ("$a[0]", "list[int]"), ("a[0] + [5]", "list[int]"), ("a[0][0] + 1", "int"), ("length(a[0])", "int"), ("string(a)", "str"), ("a[0:1]", None)],
 "t": [("a", None), ("$a", None), ("a[0]", "str"), ("a[0] + \"!\"", "str"), ("a + [\"w\"]", None), ("a[0:1]", None), ("a[1] + a[0]", "str"), ("length(a)", "int")],
 "d": [("a", None), ("$a", None), ("a[\"a\"]", "int"), ("a[\"a\"] + 1", "int"), ("length(a)", "int"), ("string(a)", "str"), ("\"z\" is in a", "bool"), ("a.keys()", "list[str]")],
 "se": [("a", None), ("$a", None), ("length(a)", "int"), ("99 is in a", "bool")],
 "s": [("a", None), ("$a", None), ("a + \"!\"", None), ("\"!\" + a", None), ("a[0:1]", None), ("a[-1]", None), ("a * 2", None), ("length(a)", "int"), ("f\"<{a}>\"", None), ("a.uppered()", None), ("a === \"ab\"", "bool"), ("a if length(a) > 1 else \"n\"", None)],
 "i": [("a", None), ("$a", None), ("a + 1", None), ("-a", None), ("a * a", None), ("float(a)", "float"), ("a > 6", "bool"), ("string(a)", "str"), ("a if a > 2 else 0", None), ("[a, a]", "list[int]")],
 "f": [("a", None), ("$a", None), ("a + 1.0", None), ("-a", None), ("a > 3.0", "bool"), ("a * 2.0", None)],
 "b": [("a", None), ("$a", None), ("a + a", None), ("a[0:2]", None), ("a[-1]", "uint8"), ("length(a)", "int"), ("bytes(a)", None), ("a === bytes([1, 2, 3])", "bool"), ("string(a)", "str"), ("a.hex()", "str")],
 "u": [("a", None), ("$a", None), ("string(a)", "str"), ("a is int", "bool")],
 "o": [("a.n", "int"), ("a.n + 1", "int"), ("a.s", "str"), ("a.s + \"!\"", "str"), ("a.xs", "list[int]"), ("$a.xs", "list[int]"), ("a.xs + [5]", "list[int]"), ("a.xs[0:2]", "list[int]"), ("a.xs[-1]", "int"), ("length(a.xs)", "int"), ("string(a.xs)", "str")],
}
TYPES = {"list[int]": "li", "list[list[int]]": "lli", "list[str]": "ls", "dict[str, int]": "d", "set[int]": "se", "str": "s", "int": "i", "float": "f", "bool": "b", "bytes": "by", "uint8": "u8", "int | str": "u"}
OTHER = {"li": "[0]", "lli": "[[0]]", "ls": '["k"]', "d": '{"k": 0}', "se": "{0}", "s": '"k"', "i": "n", "f": "0.5", "b": "true", "by": "bytes(1)", "u8": "1u8", "u": "4"}
funcs, methods = [], []
for t, n in TYPES.items():
    funcs += [
        f'define function r_{n}(const v: {t}, const n: int) -> None: {{ println("r", v, n) }}',
        f'define function q_{n}(const n: int, const v: {t}) -> None: {{ println("q", v, n) }}',
        f"define function k_{n}(v: {t}, const n: int) -> {t}: {{ if n > 1000: {{ v = {OTHER[n]} }} return v }}",  # a parameter that the function may change: a copy
        f"define function rest_{n}(const n: int, *vs: {t}) -> None: {{ println(\"rest\", n, length(vs), vs[0]) }}",
        f'define class H_{n}: {{\n   #public:\n      define function __construct__(const v: {t}, const n: int) -> object: {{ let self.v: {t} = v let self.n: int = n }}\n'
        f'      define function show() -> None: {{ println("h", self.v, self.n) }}\n   #protected:\n   #private:\n}}']
    methods.append(f'      define function m_{n}(const v: {t}, const n: int) -> None: {{ println("m", v, n + self.z) }}')
funcs.append('define function gen[T](const v: T, const n: int) -> T: { println("g", n) return v }')
PLACES = [
 ("read", "r_{n}({v}, {w})"), ("first", "q_{n}({w}, {v})"), ("keep", "println(k_{n}({v}, {w}))"), ("method", "us.m_{n}({v}, {w})"),
 ("print", "println({v}, {w}, {v})"), ("tuple", "let t{i}: tuple[{t}, int] = ({v}, {w})\n   println(t{i})"),
 ("generic", "println(gen({v}, {w}))"), ("named", "r_{n}(%n = {w}, %v = {v})"),
 ("ctor", "let h{i}: H_{n} = H_{n}({v}, {w})\n   h{i}.show()"), ("fnval", "let const f{i}: function[({t}, int) -> None] = r_{n}\n   f{i}({v}, {w})"),
 ("lambda", "let const f{i}: function[({t}, int) -> None] = define lambda function(const v: {t}, const n: int) -> None: {{ println(\"l\", v, n) }}\n   f{i}({v}, {w})"),
 ("rest", "rest_{n}({w}, {v}, {v})"), ("printf", "println({w}, {v})"), ("tuplef", "let t{i}: tuple[int, {t}] = ({w}, {v})\n   println(t{i})"),
 ("dict", "let dd{i}: dict[int, {t}] = {{{w}: {v}}}\n   println(dd{i})"), ("dictv", "let dd{i}: dict[str, int] = {{string({v}): {w}}}\n   println(dd{i})"),
 ("tern", "println(({v}) if {w} > 3 else ({v}))"), ("textf", "println(string({w}) + string({v}))"), ("is", "println({w} > 2 and string({v}) !== \"\", string({v}) !== \"\" and {w} > 2)"),
 ("text", "println(string({v}) + string({w}))"), ("fstr", "println(f\"{{{v}}} {{{w}}}\")"),
]
BIN = {"int": ["let z{i}: list[int] = [1, 2, 3, 4, 5, 6, 7, 8]\n   z{i}.insert(({v}) % 8, {w})\n   println(z{i})", "let z{i}: list[int] = [1, 2]\n   z{i}.extend([{w}, {v}])\n   println(z{i})", "let m{i}: dict[int, int] = {{5: 50, 12: 120}}\n   println(m{i}.get({v}, {w}), m{i}.get({w}, {v}))", "println({w} + {v}, {w} - ({v}), ({v}) - {w})", "println(({v}) // {w}, {w} % (({v}) + 100))", "println({w} > ({v}), ({v}) === {w})", "let m{i}: dict[int, int] = {{0: 0}}\n   m{i}[{v}] = {w}\n   println(m{i})", "let m{i}: dict[int, int] = {{0: 0}}\n   m{i}[{w}] = {v}\n   println(m{i})", "println(min({w}, {v}), max({v}, {w}))", "for k{i} in ({v})..{w} do: {{ print(k{i}, \"\") }}\n   println()","println({v} + {w})", "println(({v}) * {w})", "println([{v}, {w}])", "println(({v}) < {w}, max({v}, {w}))", "let c{i}: list[int] = [0]\n   c{i}[0] = ({v}) + {w}\n   println(c{i})"],
       "list[int]": ["println(({v}) + [{w}])", "let e{i}: list[list[int]] = [{v}, [{w}]]\n   println(e{i})"], "str": ["println(({v}).ljust({w} + 6, \".\"))", "println(({v}).find(\"b\", {w}), \"abzz\".replace({v}, string({w})))", "println(string({w}) + ({v}), ({v}) < string({w}))", "let m{i}: dict[str, int] = {{\"q\": 0}}\n   m{i}[{v}] = {w}\n   println(m{i})", "println(({v}) + string({w}))", "println([{v}, string({w})])"],
       "bytes": ["println(({v}) + bytes({w}))"], "float": ["println(({v}) + float({w}))"]}


def cases():
    """(declarations, body of the function) of every case"""
    i = 0
    yield [], "   let const us: Use = Use()\n   let a: Box = Box()\n   a.inside()\n   println(\"end\", a.n, a.s, a.xs, us.z)\n"
    for key, (ini, ty, w) in INIT.items():
        for v, t in VALS[key]:
            t = t or ty
            for p in [p for n, p in PLACES if not (n == "fstr" and '"' in v)] + BIN.get(t, []):
                i += 1
                body = f"   let const us: Use = Use()\n   {ini}\n   {p.format(n=TYPES[t], v=v, w=w, t=t, i=i)}\n   println(\"end\", {'a.n, a.s, a.xs' if 'Box' in ini else 'a'}, us.z)\n"
                used = [f for f in funcs if re.search(r"\b" + re.match(r"define (?:function|class) (\w+)", f).group(1) + r"\b", body)]
                yield used, body


def program(group):
    decl = []
    for used, _ in group: decl += [f for f in used if f not in decl]
    return (HEAD % {"methods": "\n".join(methods), "funcs": "\n".join(decl)} + "\n".join(f"define function c{k}() -> None: {{\n{b}}}" for k, (_, b) in enumerate(group))
            + "\ndefine function main() -> None: {\n" + "\n".join(f'   println("#{k}")\n   c{k}()' for k in range(len(group))) + "\n}\n")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--ymm", required=True); ap.add_argument("-j", type=int, default=6); ap.add_argument("--out"); ap.add_argument("--why", type=int, default=0, help="print the N most frequent refusals")
    a = ap.parse_args()
    ymm, out = os.path.abspath(a.ymm), a.out or tempfile.mkdtemp(prefix="turn_check_")
    os.makedirs(out, exist_ok=True)
    env = dict(os.environ, YMM_NO_FALLBACK="1")

    def run(*args): return subprocess.run(args, cwd=out, env=env, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, errors="replace", timeout=900)

    def write(name, text):
        with open(os.path.join(out, name), "w") as f: f.write(text)
        return name

    def report(ic):
        p = write(f"case_{ic[0]}.ymm", program([ic[1]])); r = run(ymm, "--emit-cpp", "--strict-report", p, "-o", os.devnull); os.unlink(os.path.join(out, p))
        m = re.search(r"^strict-native: (.*)", r.stdout + r.stderr, re.M)
        return m.group(1) if m else "not valid: " + "; ".join(re.findall(r"^error.*", r.stdout + r.stderr, re.M)[:1])

    def parts(text): return dict(zip(re.findall(r"^#(\d+)$", text, re.M), re.split(r"^#\d+$", text, flags=re.M)[1:]))

    def group(ng):
        n, g = ng
        p, exe = write(f"turn_{n}.ymm", program(g)), os.path.join(out, f"turn_{n}.bin")
        vm, b = run(ymm, "--quiet", p).stdout, run(ymm, "-t", p, "-o", exe)
        if not os.path.exists(exe):
            if len(g) > 1: return [x for k, c in enumerate(g) for x in group((f"{n}_{k}", [c]))]  # (a text changed in one case can make another one of the program refused)
            return [] if "cannot transpile" in b.stdout + b.stderr else [("does not build", g[0][1], "", "; ".join(re.findall(r"^.*error.*$", b.stdout + b.stderr, re.M))[:300])]
        nat = run(exe).stdout; os.unlink(exe)
        v, c = parts(vm), parts(nat)
        return [("differs", g[k][1], v.get(str(k), ""), c.get(str(k), "")) for k in range(len(g)) if v.get(str(k)) != c.get(str(k)) or str(k) not in v]

    with ThreadPoolExecutor(a.j) as ex:
        cs = list(cases()); rep = list(ex.map(report, enumerate(cs)))
        ok = [c for c, r in zip(cs, rep) if r == "yes"]
        res = [x for r in ex.map(group, enumerate(ok[i:i + 16] for i in range(0, len(ok), 16))) for x in r]
    for what, body, v, n in res: print("FAIL", what, "|", " ".join(x.strip() for x in body.split("\n")[1:-2]), "| vm", v.strip().replace("\n", " / ")[:150], "| native", n.strip().replace("\n", " / ")[:300])
    bad = [r for r in rep if r.startswith("not valid")]
    for r in sorted(set(bad)): print("FAIL the checker refuses a case:", r)
    why = {}
    for r in rep:
        if r != "yes": why[re.sub(r" at \d.*", "", r)] = why.get(re.sub(r" at \d.*", "", r), 0) + 1
    for k, n in sorted(why.items(), key=lambda p: -p[1])[:a.why]: print(f"{n:5} {k[:160]}")
    print(f"turn check: {len(cs)} cases, {len(ok)} native, {len(cs) - len(ok) - len(bad)} refused, {len(res) + len(bad)} bad")
    if not a.out: shutil.rmtree(out, ignore_errors=True)
    return 1 if res or bad else 0


if __name__ == "__main__": sys.exit(main())
