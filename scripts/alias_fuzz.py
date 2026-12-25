#!/usr/bin/env python3
"""Seeded generator of `#mode=strict` programs in which one value has several names (report D227).

usage: alias_fuzz.py --seed N --count K --out DIR

By-value, `const` and `@` parameters of five types get fields, rows, globals and locals as arguments, often the same value twice, while the
function (or one it calls) stores into, grows or replaces the original under another name: a field, a global, a reference. Some functions scan
a list in three nested loops (the value scan of D226), some loop over a field they change. A by-value parameter must keep the value it had at
the call, a loop must read the live list. Compare the VM with the native program:
scripts/transpile_check.py --ymm build/release/ymm --strict DIR"""
import argparse, os, random

TY = {"LI": "list[int]", "LS": "list[str]", "S": "str", "D": "dict[str, int]", "R": "list[list[int]]"}
FIELD = {"LI": ["v", "w"], "LS": ["names"], "S": ["tag"], "D": ["d"], "R": ["rows"]}
GLOB = {"LI": ["gv"], "LS": ["gn"], "S": ["gs"], "R": ["gr"], "D": []}
BIG = "4611686018427387904"


class G:
    def __init__(self, seed):
        self.r = random.Random(seed)
        self.n = 0
        self.funcs = []  # (name, params, is method)

    def p(self, xs):
        return self.r.choice(xs)

    def new(self, s):
        self.n += 1
        return f"{s}{self.n}"

    def num(self):
        return self.p([str(self.r.randint(0, 99)), str(self.r.randint(0, 99)), BIG + " - 1", "-5", "2147483648"])

    def lit(self, t):
        num = lambda: str(self.r.randint(0, 9))
        return {"LI": lambda: f"[{num()}, {num()}, {num()}]", "LS": lambda: f'["{num()}", "a string that is too long for the small buffer {num()}"]',
                "S": lambda: f'"text {num()} that is too long for the small buffer"', "D": lambda: f'{{"a": {num()}, "b": {num()}}}',
                "R": lambda: f"[[{num()}, {num()}, {num()}], [{num()}, {num()}, {num()}]]"}[t]()

    # every way to name a value of type t: obj is the object in reach
    def places(self, t, obj, local):
        out = [f"{obj}.{f}" for f in FIELD[t]] + GLOB[t] + local.get(t, [])
        if t == "LI":
            out += [f"{obj}.rows[{self.r.randint(0, 1)}]", "gr[0]"] + [f"{x}[1]" for x in local.get("R", [])]
        return out

    def write(self, t, x, whole):
        r = self.r
        if t == "LI":
            c = [f"{x}[{r.randint(0, 2)}] = {self.num()}", f"{x}[0] = {x}[1] % 1000 + 7", f"{x}.append({self.num()})"]
            if whole:
                c.append(f"{x} = {self.lit(t)}")
            return self.p(c)
        if t == "LS":
            c = [f'{x}[{r.randint(0, 1)}] = "changed {r.randint(0, 9)}"', f'{x}.append("more")']
            return self.p(c + ([f"{x} = {self.lit(t)}"] if whole else []))
        if t == "S":
            return self.p([f'{x} = "new {r.randint(0, 9)}"', f'{x} += "+"']) if whole else ""
        if t == "D":
            return self.p([f'{x}["a"] = {self.num()}', f'{x}["n{r.randint(0, 9)}"] = 1'] + ([f"{x} = {self.lit(t)}"] if whole else []))
        return self.p([f"{x}[0][{r.randint(0, 2)}] = {self.num()}", f"{x}[1] = {self.lit('LI')}", f"{x}.append({self.lit('LI')})"] + ([f"{x} = {self.lit(t)}"] if whole else []))

    def show(self, t, x):
        return {"LI": f"{x}[0], length({x})", "LS": f"{x}[0], length({x})", "S": x, "D": f'{x}["a"], length({x})', "R": f"{x}[0][0], length({x}), length({x}[1])"}[t]

    def func(self, method):
        r = self.r
        name = self.new("m" if method else "f")
        obj = "self" if method else "h"
        params, decl = [], [] if method else ["h: H"]
        for _ in range(r.randint(1, 3)):
            t, mode, n = self.p(["LI", "LI", "LI", "LS", "S", "D", "R"]), self.p(["", "", "const ", "@"]), self.new("p")
            params.append((n, t, mode))
            decl.append(f"{mode}{n}: {TY[t]}")
        body = []
        refs = {}
        for n, t, mode in params:
            if mode == "@":
                refs.setdefault(t, []).append(n)
        if r.random() < 0.4:
            q = self.new("q")
            body.append(f"let {q}: list[int] := @{self.p([obj + '.v', 'gv'] + refs.get('LI', []))}")
            refs.setdefault("LI", []).append(q)
        for _ in range(r.randint(1, 4)):
            c = r.random()
            t = self.p([x[1] for x in params] + ["LI", "R"])
            if c < 0.5:
                pl = self.p(self.places(t, obj, refs))
                w = self.write(t, pl, "[" not in pl and not pl.startswith("q") and not pl.startswith("p"))
                if w:
                    body.append(w)
            elif c < 0.7 and self.funcs:
                body.append(self.call(obj, refs))
            elif c < 0.85:
                f = self.p([obj + ".v", obj + ".w", obj + ".rows[0]"])
                body.append(f"for e in {f} do: {{ if length({f}) < 6: {{ {self.write('LI', f, False)} }}\n      println(\"e\", e) }}")
            else:
                scans = [n for n, ty, mode in params if ty == "LI"] + refs.get("LI", [])
                if not scans:
                    continue
                s, d = self.p(scans), self.p(self.places("LI", obj, refs))
                if "[" in d:
                    d = "gv"
                o = self.new("o")
                body.append(f"let {o}: list[int] = [0, 0, 0]")
                body.append(f"for i in 0..3 do: {{ for j in 0..3 do: {{ for k in 0..3 do: {{\n      {d}[k] = {self.p([BIG, '5'])} + k + i\n      {o}[j] = ({s}[k] - 5) % 1000 + {o}[j] % 1000\n   }} }} }}")
                body.append(f"println(\"scan\", {o})")
        for n, t, _ in params:
            body.append(f"println(\"{name} {n}\", {self.show(t, n)})")
        self.funcs.append((name, params, method))
        return f"define function {name}({', '.join(decl)}) -> None: {{\n   " + "\n   ".join(body) + "\n}"

    def call(self, obj, local):
        name, params, method = self.p(self.funcs)
        args, used = [], None
        for n, t, mode in params:
            pl = self.places(t, obj, local)
            if mode == "@":
                pl = [x for x in pl if "[" not in x and "." not in x] or None
                if not pl:
                    return "println(\"no call\")"
            a = used[1] if used and used[0] == t and self.r.random() < 0.5 and (mode != "@" or "[" not in used[1] and "." not in used[1]) else self.p(pl)
            used = (t, a)
            args.append(("@" if mode == "@" else "") + a)
        return f"{obj}.{name}({', '.join(args)})" if method else f"{name}({', '.join([obj] + args)})"


def program(seed):
    g = G(seed)
    r = g.r
    meths = [g.func(True) for _ in range(r.randint(1, 3))]
    fns = [g.func(False) for _ in range(r.randint(2, 4))]
    out = ["#mode=strict", f"~ alias_fuzz seed {seed}", f"let gv: list[int] = {g.lit('LI')}", f"let gn: list[str] = {g.lit('LS')}", f"let gs: str = {g.lit('S')}", f"let gr: list[list[int]] = {g.lit('R')}",
           "define class H: {", "   #public:", f"      let self.v: list[int] = {g.lit('LI')}", f"      let self.w: list[int] = {g.lit('LI')}", f"      let self.names: list[str] = {g.lit('LS')}",
           f"      let self.tag: str = {g.lit('S')}", f"      let self.d: dict[str, int] = {g.lit('D')}", f"      let self.rows: list[list[int]] = {g.lit('R')}"]
    out += meths + ["   #private:", "   #protected:", "}"] + fns
    calls = []
    for _ in range(r.randint(4, 8)):
        c = g.new("case")
        calls.append(c)
        out += [f"define function {c}() -> None: {{", "   let h := H()"]
        loc = {}
        for t in TY:
            n = g.new("x")
            loc[t] = [n]
            out.append(f"   let {n}: {TY[t]} = {g.lit(t)}")
        out.append(f"   try: {{ {g.call('h', loc)}\n   {g.call('h', loc)} }} catch Error as e do: {{ println(e, e.line) }}")
        out.append(f"   println(h.v, h.w, h.names, h.tag, h.d, h.rows, gv, gn, gs, gr, {', '.join(x[0] for x in loc.values())})")
        out.append("}")
    out += ["define function main() -> None: {"] + [f"   {c}()" for c in calls] + ["}"]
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
        open(os.path.join(a.out, f"afz_{s}.ymm"), "w").write(program(s))


if __name__ == "__main__":
    main()
