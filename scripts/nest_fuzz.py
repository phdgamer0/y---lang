#!/usr/bin/env python3
"""Seeded generator of `#mode=strict` programs on nested lists in counted loop nests (report D226: the native emitter versions the innermost loops).

usage: nest_fuzz.py --seed N --count K --out DIR

Each program has a few functions with one to three nested range loops over `list[list[int]]` / `list[int]` parameters: indexes that are loop
variables, bounds, literals (also negative), `k - 1`; sums, stores, side effects in front of an access, break / continue, and now and then a
statement that can change a list (append, pop, replace a row, reassign, a call that takes `@a`), which must keep the loop as written. main builds
ragged lists (rows shared on purpose), calls every function for several bounds inside try / catch and prints results, errors with line and
column, and the lists after the call. Compare the VM with the native program: scripts/transpile_check.py --ymm build/release/ymm --strict DIR"""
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


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--count", type=int, default=100)
    ap.add_argument("--out", required=True)
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)
    for i in range(a.count):
        s = a.seed * 100000 + i
        open(os.path.join(a.out, f"nfz_{s}.ymm"), "w").write(program(s))


if __name__ == "__main__":
    main()
