#!/usr/bin/env python3
"""Seeded generator of `#mode=strict` programs on nested lists in counted loop nests (report D226: the native emitter versions the innermost loops).

usage: nest_fuzz.py --seed N --count K --out DIR

Each program has a few functions with one to three nested range loops over `list[list[int]]` / `list[int]` parameters: indexes that are loop
variables, bounds, literals (also negative), `k - 1`; sums, stores, side effects in front of an access, break / continue, and now and then a
statement that can change a list (append, pop, replace a row, reassign, a call that takes `@a`), which must keep the loop as written. main builds
ragged lists (rows shared on purpose), calls every function for several bounds inside try / catch and prints results, errors with line and
column, and the lists after the call. Two programs of four come from `program2` (report D235), one from `program3` (report D236). Compare the VM with the native program: scripts/transpile_check.py --ymm build/release/ymm --strict DIR"""
import argparse, os, random


class Gen:
    def __init__(self, rng):
        self.r = rng
        self.n = 0

    def pick(self, xs):
        return self.r.choice(xs)

    def var(self, p):
        self.n += 1
        return f"{p}{self.n}"

    # an index expression over the loop variables in scope
    def idx(self, lvs, allow_neg=True):
        c = self.r.random()
        if lvs and c < 0.78:
            return self.pick(lvs)
        if c < 0.82 and lvs:
            return f"{self.pick(lvs)} - 1"
        if c < 0.86 and lvs:
            return f"{self.pick(lvs)} + 1"
        if c < 0.90:
            return self.pick(["n", "m"])
        if c < 0.93 and allow_neg:
            return self.pick(["-1", "-2", "-3"])
        return str(self.r.randint(0, 2))

    def bound(self):
        return self.pick(["n", "m", "n", "m", "length(a)", "length(b)", "2", "3", "0", "1", "n + 1", "m - 1"])

    def start(self):
        return self.pick(["0", "0", "0", "0", "1", "-1", "2"])

    def scalar(self, lvs, depth=0):
        c = self.r.random()
        if c < 0.45:
            return self.access(lvs)
        if c < 0.6 and lvs:
            return self.pick(lvs)
        if c < 0.7:
            return str(self.r.randint(0, 9))
        if depth < 2 and c < 0.9:
            return f"({self.scalar(lvs, depth + 1)} {self.pick(['+', '-', '*', '%', '//'])} {self.pick(['3', '7', '1000', str(self.r.randint(1, 9))]) if self.r.random() < 0.5 else self.scalar(lvs, depth + 1)})"
        return self.access(lvs)

    def access(self, lvs):
        c = self.r.random()
        if c < 0.75:
            return f"{self.pick(['a', 'b', 'c'])}[{self.idx(lvs)}][{self.idx(lvs)}]"
        if c < 0.9:
            return f"v[{self.idx(lvs)}]"
        return f"length({self.pick(['a', 'b', 'c', 'v'])})"

    def impure(self, lvs):
        i = self.idx(lvs, False)
        return self.pick([
            f"a[{i}].append({self.r.randint(0, 9)})",
            f"if length(a[{i}]) > 0: {{ a[{i}].pop() }}",
            f"a[{i}] = [{self.r.randint(0, 9)}, {self.r.randint(0, 9)}]",
            "if length(b) > 1: { b.pop() }",
            "shrink(@a)",
            "a = [[1, 2], [3, 4]]",
            "println(t, steps)",
            f"v.append({self.r.randint(0, 9)})",
            "let r: list[int] = @a[0]\n r.append(5)",
        ])

    def stmt(self, lvs, ind, in_loop, pure):
        c = self.r.random()
        pad = " " * ind
        if c < 0.34:
            return f"{pad}t += {self.scalar(lvs)}"
        if c < 0.46:
            return f"{pad}c[{self.idx(lvs)}][{self.idx(lvs)}] = {self.scalar(lvs)}"
        if c < 0.52:
            return f"{pad}c[{self.idx(lvs)}][{self.idx(lvs)}] += {self.scalar(lvs)}"
        if c < 0.58:
            return f"{pad}v[{self.idx(lvs)}] = {self.scalar(lvs)}"
        if c < 0.66:
            return f"{pad}steps += 1"
        if c < 0.74 and in_loop:
            return f"{pad}if {self.pick(lvs) if lvs else 'n'} {self.pick(['>', '<', '===', '!=='])} {self.r.randint(0, 3)}: {{ {self.pick(['break', 'continue', 'steps += 10'])} }}"
        if c < 0.80:
            return f"{pad}let {self.var('x')}: int = {self.scalar(lvs)}"
        if c < 0.86 and not pure:
            return pad + self.impure(lvs).replace("\n", "\n" + pad)
        return f"{pad}t += {self.scalar(lvs)}"

    def nest(self, ind, lvs, depth, maxd, pure):
        out = []
        pad = " " * ind
        v = "ijk"[len(lvs)]
        out.append(f"{pad}for {v} in {self.start()}..{self.bound()} do: {{")
        lv2 = lvs + [v]
        body = []
        for _ in range(self.r.randint(1, 3)):
            if depth + 1 < maxd and self.r.random() < 0.5:
                body += self.nest(ind + 3, lv2, depth + 1, maxd, pure)
            else:
                body.append(self.stmt(lv2, ind + 3, True, pure))
        # `let x` names must be unique inside the body: they are (var counter) and are never read, which the checker allows
        out += body
        out.append(f"{pad}}}")
        return out

    def func(self, k):
        pure = self.r.random() < 0.7
        lines = [f"define function f{k}(a: list[list[int]], b: list[list[int]], c: list[list[int]], v: list[int], n: int, m: int) -> int: {{",
                 "   let t: int = 0", "   let steps: int = 0"]
        for _ in range(self.r.randint(1, 2)):
            lines += self.nest(3, [], 0, self.r.randint(1, 3), pure)
        lines += ["   return t * 100 + steps", "}"]
        return lines


def val(r):
    c = r.random()
    if c < 0.8:
        return str(r.randint(0, 9))
    if c < 0.88:
        return str(-r.randint(1, 9))
    return str(r.choice([2147483647, 2147483648, 3037000500, 4000000000, -2147483648]))


def mm_func(r, k):
    op = r.choice(["a[i][k] * b[k][j] % 1000", "a[i][k] * b[k][j]", "a[i][k] * b[k][j] // 7", "a[i][k] + b[k][j] % 10", "a[i][k] * a[j][k] % 100"])
    tgt = r.choice(["c", "c", "c", "a"])
    st = r.choice(["s", "s", "s + 4000000000", "-s"])
    lo = r.choice(["0", "0", "1"])
    return [f"define function f{k}(a: list[list[int]], b: list[list[int]], c: list[list[int]], v: list[int], n: int, m: int) -> int: {{",
            f"   for i in {lo}..n do: {{", f"      for j in 0..{r.choice(['m', 'n'])} do: {{", "         let s: int = 0",
            f"         for k in 0..{r.choice(['n', 'm'])} do: {{ s += {op} }}",
            f"         {tgt}[i][j] = {st}", "      }", "   }", "   return 0", "}"]


def shape(r, name):
    kind = r.random()
    rows = r.randint(2, 4) if r.random() < 0.85 else r.randint(0, 1)
    if kind < 0.6:
        w = r.randint(2, 4) if r.random() < 0.9 else r.randint(0, 1)
        body = ", ".join("[" + ", ".join(val(r) for _ in range(w)) + "]" for _ in range(rows))
    elif kind < 0.85:
        body = ", ".join("[" + ", ".join(str(r.randint(0, 9)) for _ in range(r.randint(1, 4))) + "]" for _ in range(rows))
    else:  # shared rows
        body = f"{name}r, [1, 2, 3], {name}r, {name}r"
    return body


def program(seed):
    r = random.Random(seed)
    g = Gen(r)
    out = ["#mode=strict", f"~ nest_fuzz seed {seed}",
           "define function shrink(@m: list[list[int]]) -> None: {", "   if length(m) > 0 and length(m[0]) > 0: { m[0].pop() }", "}"]
    nf = r.randint(2, 4)
    for k in range(nf):
        out += mm_func(r, k) if r.random() < 0.4 else g.func(k)
    calls = []
    for case in range(r.randint(3, 5)):
        for k in range(nf):
            n, m = r.randint(0, 4), r.randint(0, 4) if r.random() < 0.9 else 0
            cn = f"case{case}_{k}"
            calls.append(cn)
            out.append(f"define function {cn}() -> None: {{")
            for name in "abc":
                out.append(f"   let {name}r: list[int] = [{r.randint(0, 9)}, {r.randint(0, 9)}, {r.randint(0, 9)}]")
                out.append(f"   let {name}: list[list[int]] = [{shape(r, name)}]")
            out.append(f"   let v: list[int] = [{', '.join(str(r.randint(0, 9)) for _ in range(r.randint(0, 5)))}]")
            out.append(f"   try: {{ println(f{k}(a, b, c, v, {n}, {m})) }} catch Error as e do: {{ println(e, e.line, e.col) }}")
            out.append("   println(a, b, c, v)")
            out.append("}")
    out.append("define function main() -> None: {")
    out += [f"   {c}()" for c in calls]
    out.append("}")
    return "\n".join(out) + "\n"


# D235: what the interval planner reasons about: flat `i * n + j` indexes, `while` counters, guards that narrow a variable, scalar and list fields, globals,
# reference parameters, elements used as indexes, `% //`, min / max / abs, three levels of lists, numbers near the end of 64 bits
class Ival:
    def __init__(self, r):
        self.r, self.k = r, 0

    def pick(self, xs):
        return self.r.choice(xs)

    def name(self, p):
        self.k += 1
        return f"{p}{self.k}"

    def atom(self, vs):
        c = self.r.random()
        if vs and c < 0.62:
            return self.pick(vs)
        if c < 0.78:
            return self.pick(["n", "m", "w.n", "GN"])
        if c < 0.80:
            return self.pick(["big", "w.off"])
        return str(self.r.randint(0, 4))

    def ix(self, vs, d=0):
        c = self.r.random()
        if c < 0.38 or d > 2:
            return self.atom(vs)
        if c < 0.56 and len(vs) >= 2:
            return f"{self.pick(vs)} * {self.pick(['n', 'm', 'w.n', '3', 'GN'])} + {self.pick(vs)}"
        if c < 0.72:
            return f"{self.ix(vs, d + 1)} {self.pick(['+', '-', '+', '-'])} {self.pick(['1', '1', '2', self.atom(vs)])}"
        if c < 0.80:
            return f"({self.ix(vs, d + 1)}) {self.pick(['%', '//'])} {self.pick(['n', 'm', '3', '4', 'length(p)', 'length(v)', '(m - 2)'])}"
        if c < 0.86:
            return f"{self.pick(['min', 'max'])}({self.ix(vs, d + 1)}, {self.atom(vs)})"
        if c < 0.88:
            return f"abs({self.ix(vs, d + 1)})"
        if c < 0.96:
            return f"p[{self.ix(vs, d + 1)}]"
        return f"length({self.pick(['v', 'p', 'w.d', 'G'])}) - {self.r.randint(0, 2)}"

    def place(self, vs):
        c = self.r.random()
        if c < 0.5:
            return f"{self.pick(['v', 'v', 'u', 'p', 'w.d', 'w.d', 'G'])}[{self.ix(vs)}]"
        if c < 0.88:
            return f"{self.pick(['a', 'a', 'w.g'])}[{self.ix(vs)}][{self.ix(vs)}]"
        return f"q[{self.ix(vs)}][{self.ix(vs)}][{self.ix(vs)}]"

    def val(self, vs):
        c = self.r.random()
        if c < 0.5:
            return self.place(vs)
        if c < 0.7:
            return self.ix(vs)
        return f"{self.place(vs)} {self.pick(['+', '-', '*'])} {self.pick([self.place(vs), self.atom(vs), '7'])}"

    def cond(self, vs):
        c = f"{self.ix(vs)} {self.pick(['<', '<=', '>', '>=', '===', '!=='])} {self.pick([self.atom(vs), 'length(v)', 'length(a)', self.place(vs), '0'])}"
        if vs and self.r.random() < 0.6:
            c = f"{self.pick(vs)} {self.pick(['<', '<=', '>', '>=', '==='])} {self.pick(['n', 'm', '1', '2', '3', 'length(v)', 'length(p)', 'n - 1'])}"
        if self.r.random() < 0.3:
            c += f" {self.pick(['and', 'and', 'or'])} {self.cond(vs)}"
        return c

    def stmt(self, vs, muts, pad, loop):
        c = self.r.random()
        if c < 0.30:
            return [f"{pad}t += {self.val(vs)}"]
        if c < 0.48:
            return [f"{pad}{self.place(vs)} {self.pick(['=', '=', '+='])} {self.val(vs)}"]
        if c < 0.60:
            x = self.name("x")
            out = [f"{pad}let {x}: int = {self.ix(vs)}"]
            vs.append(x)
            return out + [f"{pad}t += {self.place(vs)}"]
        if c < 0.68 and muts:
            m = self.pick(muts)
            return [f"{pad}{m} {self.pick(['=', '+=', '-='])} {self.pick(['1', '2', self.atom(vs)])}"]
        if c < 0.72:
            return [f"{pad}{self.pick(['w.n', 'w.off', 'GN', 'rn'])} {self.pick(['+=', '='])} {self.pick(['1', '2', 'n'])}"]
        if c < 0.76 and loop:
            return [f"{pad}if {self.cond(vs)}: {{ {self.pick(['break', 'continue'])} }}"]
        if c < 0.94:
            out = [f"{pad}if {self.cond(vs)}: {{"] + self.stmt(list(vs), muts, pad + "   ", loop)
            if self.r.random() < 0.3:
                out += [f"{pad}}} elif {self.cond(vs)}: {{"] + self.stmt(list(vs), muts, pad + "   ", loop)
            if self.r.random() < 0.4:
                out += [f"{pad}}} else: {{"] + self.stmt(list(vs), muts, pad + "   ", loop)
            return out + [f"{pad}}}"]
        return [f"{pad}steps += 1"]

    def loop(self, vs, muts, pad, d):
        out, vs, muts = [], list(vs), list(muts)
        v = self.name("k")
        hi = self.pick(["n", "m", "n", "m", "w.n", "GN", "rn", "length(v)", "length(a)", "n - 1", "n * m", "3", "p[0]"] + vs)
        lo = self.pick(["0", "0", "0", "1", "-1", "2"] + vs)
        inner = pad + "   "
        if self.r.random() < 0.5:
            head = self.pick([f"{lo}..{hi}", f"{lo}..{hi}", f"{lo}...{hi}", f"range({lo}, {hi}, {self.pick(['1', '2', '3'])})", f"range({hi}, {lo}, -1)"])
            out.append(f"{pad}for {v} in {head} do: {{")
            tail = []
            vs.append(v)
        elif self.r.random() < 0.5:  # `for let k = a if k < b then k++ do: {`: `continue` runs the steps, and a name of the body is not the one they change
            up = self.r.random() < 0.65
            vs.append(v)
            g = f"{v} {self.pick(['<', '<', '<='])} {hi}" if up else f"{v} {self.pick(['>=', '>'])} {self.pick(['0', '0', lo])}"
            if self.r.random() < 0.3:
                g = self.pick([f"{g} and {self.cond(vs)}", f"{self.cond(vs)} and {g}"])
            step = self.pick([f"{v}++" if up else f"{v}--", f"{v} {'+=' if up else '-='} {self.pick(['1', '2', '3'])}", f"{v} {'+=' if up else '-='} {self.pick(['1', '2', '3'])}"])
            step += self.pick(["", "", "", ", z++", ", z -= 2", f", t += {self.place(vs)}", f", z = {self.ix(vs)}"])
            out += [f"{pad}for let {v} = {lo if up else hi} if {g} then {step} do: {{", f"{inner}fuse += 1", f"{inner}if fuse > 400: {{ return -1 }}"]
            if self.r.random() < 0.3:
                out.append(f"{inner}if {self.cond(vs)}: {{ continue }}")
            if self.r.random() < 0.1:
                out += [f"{inner}let z: int = {self.ix(vs)}", f"{inner}t += {self.pick(['v', 'u', 'p'])}[z]"]
            tail = []
        else:
            up = self.r.random() < 0.65
            step = self.pick(["1", "1", "1", "2"])
            out.append(f"{pad}let {v}: int = {lo if up else hi}")
            vs.append(v)
            g = f"{v} {self.pick(['<', '<', '<='])} {hi}" if up else f"{v} {self.pick(['>=', '>'])} {self.pick(['0', '0', lo])}"
            if self.r.random() < 0.3:
                g = self.pick([f"{g} and {self.cond(vs)}", f"{self.cond(vs)} and {g}"])
            tail = [f"{inner}{v} {'+=' if up else '-='} {step}"] if self.r.random() < 0.8 else [f"{inner}{v}{'++' if up else '--'}"]
            # a fuse: some bodies change the counter or `continue` past the step
            tail = [f"{inner}fuse += 1", f"{inner}if fuse > 400: {{ return -1 }}"] + tail
            out.append(f"{pad}while {g} do: {{")
            if self.r.random() < 0.3:
                tail, pre = [], tail
                out += pre
        body = []
        for _ in range(self.r.randint(1, 3)):
            if d < 3 and self.r.random() < 0.45:
                body += self.loop(vs, muts + ([v] if tail and self.r.random() < 0.15 else []), inner, d + 1)
            else:
                body += self.stmt(vs, muts, inner, not tail)
        return out + body + tail + [f"{pad}}}"]

    def func(self, k):
        lines = [f"define function f{k}(a: list[list[int]], q: list[list[list[int]]], @v: list[int], u: list[int], p: list[int], w: W, n: int, m: int, @rn: int, big: int) -> int: {{",
                 "   let t: int = 0", "   let steps: int = 0", "   let fuse: int = 0", "   let z: int = 1"]
        for _ in range(self.r.randint(1, 2)):
            lines += self.loop([], ["z"], "   ", 1)
        return lines + ["   return t * 10 + steps + z", "}"]


def program2(seed):
    r = random.Random(seed)
    g = Ival(r)
    small = lambda lo, hi: "[" + ", ".join(str(r.randint(0, 4)) if r.random() < 0.97 else str(r.choice([-1, 9223372036854775807, -9223372036854775807, 7])) for _ in range(r.randint(lo, hi))) + "]"
    grid = lambda: "[" + ", ".join(small(3, 6) for _ in range(r.randint(2, 6))) + "]"
    out = ["#mode=strict", f"~ nest_fuzz seed {seed} (intervals)", f"let GN: int = {r.randint(0, 4)}", f"let G: list[int] = {small(4, 12)}",
           "define class W: {", "   #public:", "   let self.n: int = 0", "   let self.off: int = 0", "   let self.d: list[int] = []", "   let self.g: list[list[int]] = []",
           "   define function __construct__(n: int, off: int, d: list[int], g: list[list[int]]) -> None: {", "      self.n = n", "      self.off = off", "      self.d = d", "      self.g = g", "   }",
           "   #protected:", "   #private:", "}"]
    nf = r.randint(2, 3)
    for k in range(nf):
        out += g.func(k)
    calls = []
    for case in range(r.randint(3, 5)):
        for k in range(nf):
            cn = f"case{case}_{k}"
            calls.append(cn)
            out += [f"define function {cn}() -> None: {{", f"   GN = {r.randint(0, 4)}", f"   let a: list[list[int]] = {grid()}", f"   let q: list[list[list[int]]] = [{grid()}, {grid()}, {grid()}]",
                    f"   let v: list[int] = {small(4, 16)}", f"   let u: list[int] = {'v' if r.random() < 0.3 else small(4, 16)}", f"   let p: list[int] = {small(3, 6)}",
                    f"   let w: W = W({r.randint(0, 4)}, {r.randint(-1, 3)}, {'v' if r.random() < 0.3 else small(4, 16)}, {'a' if r.random() < 0.3 else grid()})", f"   let rn: int = {r.randint(0, 4)}",
                    f"   try: {{ println(f{k}(a, q, @v, u, p, w, {r.randint(0, 4)}, {r.randint(0, 5)}, @rn, {r.choice(['1', '9223372036854775807', '4611686018427387904', '0'])})) }} catch Error as e do: {{ println(e, e.line, e.col) }}",
                    "   println(a, q, v, u, p, G, GN, rn)", "   println(w.n, w.off, w.d, w.g)", "}"]
    out.append("define function main() -> None: {")
    out += [f"   {c}()" for c in calls]
    out.append("}")
    return "\n".join(out) + "\n"


class Values:
    """Loops that add up, chain and fold int values close to the 64-bit limits (report D236: the bound of what a nest can store, worked out in front of it)."""

    def __init__(self, r):
        self.r = r
        self.k = 0

    def pick(self, xs):
        return self.r.choice(xs)

    def name(self, p):
        self.k += 1
        return f"{p}{self.k}"

    def elem(self, vs):
        i, j = self.pick(vs), self.pick(vs)
        return self.pick([f"a[{i}][{j}]", f"b[{i}][{j}]", f"v[{i}]", f"u[{i}]", f"u[{j}]", f"v[{i} % n]", f"a[({i} + {j} + n) % n][{j}]", f"o[{i}]"])

    def call(self, vs, xs):
        return f"h{self.r.randint(0, 2)}({self.pick(['a', 'b', 'c'])}, {self.pick(['v', 'u', 'o'])}, {self.pick(vs + xs[-1:])}, {self.pick(vs)}, n)"

    # a function that only computes: the loops may call a copy of it without checks
    def helper(self, k):
        self.k += 1
        guard = self.pick(["", "   if i < 0 or i >= n: { return 0 }", "   if j >= length(v): { return j }", "   if i > j: { return v[j] }"])
        body = self.pick([
            ["   return g[i][j]"], ["   return g[(i + n - 1) % n][(j + 1) % n] * 2 - v[i]"], ["   return i * n + j"], ["   return (v[i] * 31 + v[j]) % 1000003"],
            ["   let r: int = 0", "   for d in 0..n do: { r += g[i][d] }", "   return r"],
            ["   let r: int = v[i]", "   for d in (0 - 1)..2 do: {", "      for e in (0 - 1)..2 do: {", "         if d !== 0 or e !== 0: { r += g[(i + d + n) % n][(j + e + n) % n] }", "      }", "   }", "   return r"],
            ["   let r: int = i", "   let q: int = 0", "   while q < n do: { r = max(r, v[q] + j) q += 1 }", "   return r if r > 0 else 0 - r"],
            ["   i += j", "   return v[i % n] + v[j]"]])
        return [f"define function h{k}(g: list[list[int]], v: list[int], i: int, j: int, n: int) -> int: {{"] + ([guard] if guard else []) + body + ["}"]

    def term(self, vs, xs):
        c = self.r.random()
        if c < 0.12:
            return self.call(vs, xs)
        if c < 0.5:
            return self.elem(vs)
        if c < 0.75 and xs:
            return self.pick(xs)
        if c < 0.85:
            return self.pick(vs)
        return self.pick(["1", "2", "3", "31", "big", "1000003", "n"])

    def expr(self, vs, xs, d=0):
        c = self.r.random()
        if d > 1 or c < 0.25:
            return self.term(vs, xs)
        a, b = self.expr(vs, xs, d + 1), self.expr(vs, xs, d + 1)
        if c < 0.70:
            return f"({a} {self.pick(['+', '+', '-', '*'])} {b})"
        if c < 0.80:
            return f"({a} {self.pick(['%', '//'])} {self.pick(['7', '1000', 'n', '1000000007', 'big'])})"
        if c < 0.92:
            return f"{self.pick(['min', 'max'])}({a}, {b})"
        return f"({a} if {self.cond(vs, xs)} else {b})"

    def cond(self, vs, xs):
        return f"{self.term(vs, xs)} {self.pick(['<', '<=', '>', '>=', '===', '!=='])} {self.term(vs, xs)}"

    def stmt(self, vs, xs, pad, d):
        c = self.r.random()
        acc = self.pick(["s", "t", "h"] + [x for x in xs if x.startswith("x")])
        if c < 0.20:
            return [f"{pad}{acc} {self.pick(['+=', '+=', '+=', '-='])} {self.elem(vs)}"]
        if c < 0.30:
            return [f"{pad}{acc} {self.pick(['+=', '+=', '-='])} {self.expr(vs, [], 1)}"]
        if c < 0.42:
            return [f"{pad}{acc} = {self.pick([f'({acc} * 31 + {self.elem(vs)}) % 1000003', f'max({acc}, {self.elem(vs)})', f'min({acc}, {self.elem(vs)} + 1)', f'{acc} + {self.elem(vs)} * {self.elem(vs)}', f'{acc} // 2', self.expr(vs, xs)])}"]
        if c < 0.58:
            i = self.pick(vs)
            return [f"{pad}{self.pick([f'v[{i}]', f'v[{i} % n]', f'o[{i}]', f'c[{i}][{self.pick(vs)}]'])} {self.pick(['=', '+=', '+=', '-='])} {self.expr(vs, xs, 1)}"]
        if c < 0.72:
            x = self.pick(["s", "t"]) if self.r.random() < 0.08 else self.name("x")
            out = [f"{pad}let {x}: int = {self.expr(vs, xs)}"]
            xs.append(x)
            return out
        if c < 0.78:
            return [f"{pad}{self.pick(['s', 't', 'h'])}{self.pick(['++', '--'])}"]
        if c < 0.82:
            return [f"{pad}let y: int = s", f"{pad}s = t", f"{pad}t = {self.pick(['y', 'y + s', 'y + 1'])}"]
        out = [f"{pad}if {self.cond(vs, xs)}: {{"] + self.stmt(vs, list(xs), pad + "   ", d)
        if self.r.random() < 0.4:
            out += [f"{pad}}} else: {{"] + self.stmt(vs, list(xs), pad + "   ", d)
        return out + [f"{pad}}}"]

    def loop(self, vs, xs, pad, d):
        v, xs, inner = self.name("k"), list(xs), pad + "   "
        hi = self.pick(["n", "n", "n", "m", "length(v)", "length(a)"])
        body = []
        if self.r.random() < 0.6:
            out, tail = [f"{pad}for {v} in {self.pick(['0', '0', '0', '1'])}{self.pick(['..', '..', '..', '...'])}{hi} do: {{"], []
        elif self.r.random() < 0.4:
            out, tail = [f"{pad}for let {v} = {self.pick(['0', '0', '1'])} if {v} < {hi} then {v}{self.pick(['++', '++', ' += 2'])}{self.pick(['', '', ', t++', ', h -= 1'])} do: {{"], []
            if self.r.random() < 0.3:
                body = [f"{inner}if {self.cond(vs + [v], xs)}: {{ s += 1 continue }}"]
        else:
            out, tail = [f"{pad}let {v}: int = 0", f"{pad}while {v} < {hi} do: {{"], [f"{inner}{v} += 1"]
            if self.r.random() < 0.3:
                body = [f"{inner}fuse += 1", f"{inner}if fuse > 300: {{ break }}"]
                if self.r.random() < 0.5:
                    body += [f"{inner}if {self.cond(vs + [v], xs)}: {{ s += 1 continue }}"]
        vs = vs + [v]
        if self.r.random() < 0.3:
            body += [f"{inner}let {self.pick(['s', 'z'])}: int = 0"]
        for _ in range(self.r.randint(1, 3)):
            body += self.stmt(vs, xs, inner, d)
        if d < 3 and self.r.random() < (0.95 if d == 1 else 0.5):
            body += self.loop(vs, xs, inner, d + 1)
            if self.r.random() < 0.5:
                body += self.stmt(vs, xs, inner, d)
        return out + body + tail + [f"{pad}}}"]

    def func(self, k):
        lines = [f"define function f{k}(a: list[list[int]], b: list[list[int]], @c: list[list[int]], @v: list[int], u: list[int], @o: list[int], n: int, m: int, big: int) -> int: {{",
                 f"   let s: int = {self.pick(['0', '0', '1', 'big'])}", "   let t: int = 0", f"   let h: int = {self.pick(['0', '7', 'n'])}", "   let fuse: int = 0"]
        for _ in range(self.r.randint(1, 2)):
            lines += self.loop([], [], "   ", 1)
        return lines + ["   println(s, t, h)", "   return fuse", "}"]


def program3(seed):
    r = random.Random(seed)
    g = Values(r)
    out = ["#mode=strict", f"~ nest_fuzz seed {seed} (values)"]
    for k in range(3):
        out += g.helper(k)
    nf = r.randint(2, 3)
    for k in range(nf):
        out += g.func(k)
    limits = [9, 1000, 2147483647, 3037000499, 1152921504606846976, 2305843009213693951, 4611686018427387904, 9223372036854775807]
    calls = []
    for case in range(r.randint(3, 5)):
        n = r.randint(1, 5)
        top = r.choice(limits) if r.random() < 0.5 else 9223372036854775807 // (r.choice([n, n * n, n * n * n, n * n + 1, n - 1 or 1]) * r.choice([1, 1, 2, 3]))
        share = r.choice([0.1, 0.4, 0.9])
        num = lambda: str(r.choice([r.randint(0, min(top, 9)), r.randint(0, 9), top if r.random() < share else 1, top if r.random() < share else 1, -top if r.random() < 0.3 else 2]))
        row = lambda w: "[" + ", ".join(num() for _ in range(w)) + "]"
        grid = lambda: "[" + ", ".join(row(n + 3 - (r.randint(1, 3) if r.random() < 0.04 else 0)) for _ in range(n + 3)) + "]"
        for k in range(nf):
            cn = f"case{case}_{k}"
            calls.append(cn)
            out += [f"define function {cn}() -> None: {{", f"   let a: list[list[int]] = {grid()}", f"   let b: list[list[int]] = {'a' if r.random() < 0.2 else grid()}", f"   let c: list[list[int]] = {'a' if r.random() < 0.2 else grid()}",
                    f"   let v: list[int] = {row(n + 3)}", f"   let u: list[int] = {'v' if r.random() < 0.2 else row(n + 3)}", f"   let o: list[int] = {row(n + 3)}",
                    f"   try: {{ println(f{k}(a, b, @c, @v, u, {'@v' if r.random() < 0.15 else '@o'}, {n}, {r.randint(0, n + 1)}, {r.choice([1, 5, top, -top])})) }} catch Error as e do: {{ println(e, e.line, e.col) }}",
                    "   println(a, b, c, v, u, o)", "}"]
    out.append("define function main() -> None: {")
    out += [f"   {c}()" for c in calls]
    out.append("}")
    return "\n".join(out) + "\n"


def program4(seed):
    """Fixed-width lists and accumulators whose sums end close to the limits of their type."""
    r = random.Random(seed)
    top = {"int8": 127, "uint8": 255, "int16": 32767, "int32": 2147483647, "uint32": 4294967295, "int64": 9223372036854775807}
    pick = r.choice
    out, calls = ["#mode=strict", f"~ nest_fuzz seed {seed} (fixed-width values)"], []
    for k in range(r.randint(2, 3)):
        T = pick(list(top))
        n = r.randint(2, 6)
        el = lambda vs: pick([f"a[{pick(vs)}]", f"b[{pick(vs)}]", f"a[{pick(vs)} * n + {pick(vs)}]", f"b[{pick(vs)} * n + {pick(vs)}]", "x"])
        def val(vs):
            c = r.random()
            if c < 0.5:
                return el(vs)
            return f"{el(vs)} {pick(['*', '*', '+', '-', '%', '//'] if T == 'int64' else ['*', '*', '+', '-', '%'])} {el(vs)}"
        def st(vs, pad):
            c, i, j = r.random(), pick(vs), vs[-1]
            if c < 0.25:
                return f"{pad}c[{pick([f'{i} * n + {j}', f'{j} * n + {i}', j, f'{j} + 1', f'{i} + {j}', f'n * {i} + {j}'])}] {pick(['+=', '+=', '-='])} {val(vs)}"
            if c < 0.45:
                return f"{pad}d[{pick([i, j, f'{j} + 1', f'{i} * n + {j}'])}] {pick(['+=', '+=', '=', '-='])} {val(vs)}"
            if c < 0.65:
                return f"{pad}s {pick(['+=', '+=', '-='])} {val(vs)}"
            if c < 0.75:
                return f"{pad}s = {pick(['min', 'max'])}(s, {el(vs)})"
            if c < 0.85:
                return f"{pad}c[{j} + 1] = c[{j}] + {el(vs)}"
            return f"{pad}if {el(vs)} {pick(['<', '>', '===', '>='])} {el(vs)}: {{ {st(vs, '')} }}"
        vs = ["i", "k", "j"][: r.randint(2, 3)]
        out += [f"define function f{k}(a: list[{T}], b: list[{T}], @c: list[{T}], @d: list[{T}], n: int, x: {T}) -> None: {{", f"   let s: {T} = {pick(['0', '1', 'x'])}"]
        pad = "   "
        for d, v in enumerate(vs):
            out.append(f"{pad}for {v} in {pick(['0', '0', '0', '1'])}..{pick(['n', 'n', 'n', 'n * n'] if v == 'j' and T != 'int8' else ['n'])} do: {{" if v != "j" or r.random() < 0.8 else f"{pad}for {v} in 0..n do: {{")
            pad += "   "
            if d + 1 < len(vs) and r.random() < 0.4:
                out.append(st(vs[: d + 1], pad))
        out += [st(vs, pad) for _ in range(r.randint(1, 2))]
        for _ in vs:
            pad = pad[:-3]
            out.append(pad + "}")
        out += ["   println(s)", "}"]
        for case in range(3):
            big = pick([3, 9, max(1, top[T] // (n * pick([1, 2, 3, 4, n]))), max(1, int((top[T] // n) ** 0.5)), top[T]])
            lo = 0 if T[0] == "u" or r.random() < 0.6 else -big
            row = lambda w: "[" + ", ".join(str(pick([r.randint(lo, big), big, 1, 0])) for _ in range(w)) + "]"
            cn = f"case{case}_{k}"
            calls.append(cn)
            out += [f"define function {cn}() -> None: {{", f"   let a: list[{T}] = {row(n * n + 6)}", f"   let b: list[{T}] = {row(n * n + 6)}", f"   let c: list[{T}] = {'a' if r.random() < 0.2 else '[' + ', '.join(['0'] * (n * n + 6)) + ']'}",
                    f"   let d: list[{T}] = {row(n * n + 6)}",
                    f"   try: {{ f{k}(a, {'a' if r.random() < 0.2 else 'b'}, @c, {'@c' if r.random() < 0.1 else '@d'}, {n}, {r.randint(0, min(big, 9))}) }} catch Error as e do: {{ println(e, e.line, e.col) }}", "   println(a, b, c, d)", "}"]
    out.append("define function main() -> None: {")
    out += [f"   {c}()" for c in calls]
    out.append("}")
    return "\n".join(out) + "\n"


def program5(seed):
    """loops over chains (`c = prev[c]`), values bounded by the two sides of a condition, reads of a bytes, and a text that grows on the way"""
    r = random.Random(seed)
    pick = r.choice
    out, calls = ["#mode=strict", f"~ generated by scripts/nest_fuzz.py --links, seed {seed}"], []

    def bound(hi):
        return pick(["n", "n", "m", "length(xs)", "length(prev)", "length(d)", "i", "i + 1", "n - i"] if hi else ["0", "0", "0", "0", "1", "-1", "-2", "m"])

    def both(v):  # a condition that bounds v on two sides (or nearly)
        a = pick([f"{v} >= {bound(0)}", f"{v} > {bound(0)}", f"{bound(0)} <= {v}", f"{v} >= 0"])
        b = pick([f"{v} < {bound(1)}", f"{v} <= {bound(1)}", f"{bound(1)} > {v}", f"{v} < n"])
        c = [a, b]
        r.shuffle(c)
        if r.random() < 0.3:
            c.insert(r.randint(0, 2), pick(["s < 900", "steps < 6", f"xs[{v}] !== 3", f"{v} !== 2"]))
        return " and ".join(c)

    def out_of(v):
        return " or ".join([pick([f"{v} < 0", f"{v} < {bound(0)}"]), pick([f"{v} >= {bound(1)}", f"{v} > {bound(1)}", f"{v} >= n"])])

    def ix(v):
        return pick([v, v, v, v, f"{v} + 1", f"{v} - 1", f"n - {v}", f"{v} * 2", "i", f"i - {v}", f"{v} % 4"])

    def el(v):
        return pick([f"xs[{ix(v)}]", f"prev[{ix(v)}]", f"int(d[{ix(v)}])", f"int(d[{ix(v)}])", f"int(d[{ix(v)}]) * xs[{ix(v)}]", v, f"xs[{ix(v)}] % 5", f"int(d[{ix(v)}]) * 2654435761"])

    def word(v):
        return pick(['"o"', '", "', f"string({el(v)})", f'"a" if {el(v)} > 2 else "b"', f'mark if {el(v)} !== {el(v)} else string({v})', "mark"])

    def body(v, pad, deep):
        b = []
        for _ in range(r.randint(1, 3)):
            c = r.random()
            if c < 0.4:
                b.append(f"{pad}s += {el(v)}" if r.random() < 0.7 else f"{pad}log += {word(v)}")
            elif c < 0.5:
                b.append(f"{pad}xs[{ix(v)}] = {el(v)}")
            elif c < 0.58:
                b.append(f"{pad}if d[{ix(v)}] {pick(['===', '!==', '<', '>='])} d[{ix(v)}]: {{ s += 1 }}")
            elif c < 0.68 and deep:
                b += [f"{pad}for let t = 0 if t < {pick(['3', 'n - ' + v, 'm', 'n - i'])} then t++ do: {{", f"{pad}   if d[{v} + t] !== d[{pick(['i + t', 't', v])}]: {{ break }}", f"{pad}   s += {el('t')}", pad + "}"]
            elif c < 0.8:
                b += [f"{pad}if {both(v)}: {{", f"{pad}   s += {el(v)}", f"{pad}   {pick([v + ' = ' + el(v), v + ' += 1', 's += ' + el(v)])}", f"{pad}   s += {el(v)}", pad + "}"]
            else:
                b.append(f"{pad}if {out_of(v)}: {{ {pick(['continue', 'break', 's += 7'])} }}" if deep == 2 else f"{pad}s -= {el(v)}")
        return b

    for k in range(3):
        at = pick(["@", ""])
        out += [f"define function f{k}({at}xs: list[int], const prev: list[int], const d: bytes, const n: int, const m: int) -> int: {{", "   let s: int = 0", "   let steps: int = 0", '   let log: str = ""', '   let const mark: str = "+-"']
        kind = r.random()
        if kind < 0.45:  # a chain for every i
            out += [f"   for let i = {pick(['0', '0', '1'])} if i < {pick(['n', 'n', 'm', 'length(d)'])} then i++ do: {{", f"      let c: int = {pick(['i - 1', 'prev[i]', 'xs[i]', 'n'])}", f"      while {both('c')} and steps < 40 do: {{", "         steps += 1"]
            out += body("c", "         ", 1)
            out += [f"         {pick(['c = prev[c]', 'c = prev[c]', 'c = xs[c] - 1', 'c -= 2', 'c = (c * 7 + 3) % 11 - 1'])}"]
            if r.random() < 0.5:
                out += body("c", "         ", 0)
            out += ["      }", "   }"]
        else:  # a value looked up in every turn
            out += [f"   for let i = 0 if i < {pick(['n', 'm', 'length(xs)'])} then i++ do: {{", f"      let c: int = {pick(['xs[i]', 'xs[i] * 3 - i', 'prev[i] + 1', 'int(d[i]) - 97'])}"]
            out += [f"      if {out_of('c')}: {{ continue }}"] if r.random() < 0.4 else []
            out += [f"      if {both('c')}: {{"] + body("c", "         ", 1) + ["      }"] if r.random() < 0.7 else body("c", "      ", 2)
            out += ["   }"]
        out += ["   println(log)", "   return s * 100 + steps", "}"]
        for case in range(4):
            w = r.randint(0, 7)
            row = lambda lo, hi, n: "[" + ", ".join(str(r.randint(lo, hi)) for _ in range(n)) + "]"
            big = pick([6, 6, 6, 9, 9000000000000000000])
            cn = f"case{case}_{k}"
            calls.append(cn)
            out += [f"define function {cn}() -> None: {{", f"   let xs: list[int] = {row(-1, big, w)}", f"   let const prev: list[int] = {'[' + ', '.join(str(q - 1) for q in range(w)) + ']' if r.random() < 0.5 else row(-1, w, max(0, w - pick([0, 0, 1])))}",
                    f"   let const d: bytes = bytes(\"{''.join(pick('aab') for _ in range(max(0, w - pick([0, 0, 0, 1]))))}\")",
                    f"   try: {{ println(f{k}({at}xs, prev, d, {max(0, w - pick([0, 0, 1, -1]))}, {r.randint(0, w + 1)})) }} catch Error as e do: {{ println(e, e.line, e.col) }}", "   println(xs)", "}"]
    out.append("define function main() -> None: {")
    out += [f"   {c}()" for c in calls]
    out.append("}")
    return "\n".join(out) + "\n"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--count", type=int, default=100)
    ap.add_argument("--out", required=True)
    ap.add_argument("--values", action="store_true", help="only programs of program3 (sums and chains close to the 64-bit limits)")
    ap.add_argument("--fixed", action="store_true", help="only programs of program4 (fixed-width lists and sums)")
    ap.add_argument("--links", action="store_true", help="only programs of program5 (chains, values bounded by a condition, bytes)")
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)
    for i in range(a.count):
        s = a.seed * 100000 + i
        open(os.path.join(a.out, f"nfz_{s}.ymm"), "w").write(program5(s) if a.links else program4(s) if a.fixed or (not a.values and i % 8 == 7) else program3(s) if a.values or i % 4 == 3 else program(s) if i % 4 == 0 else program2(s))


if __name__ == "__main__":
    main()
