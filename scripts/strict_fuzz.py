#!/usr/bin/env python3
"""Seeded generator of random `#mode=strict` programs inside the subset of the native backend (docs/strict-mode-log-s3.md).

usage: strict_fuzz.py --seed N --count K --out DIR [--ymm build/release/ymm]

Every program has a few typed functions (int, float, bool and str values, loops, calls between the functions) and a main that prints
checkpoints, each inside its own try/catch so one error does not hide the next. Values are chosen near the int and float edges.
With --ymm a program the strict checker refuses, or the native backend would not take, is dropped (and counted).
Run the checker on DIR: scripts/transpile_check.py --ymm build/release/ymm -j 3 DIR (VM output against native output)."""
import argparse, os, random, subprocess, sys

EDGE_INTS = [0, 1, 2, 3, 5, 7, 10, 16, 31, 32, 63, 64, 100, 255, 1000, 65536, 2**31 - 1, 2**31, 2**32, 3037000499, 3037000500,
             2**53 - 1, 2**53, 2**53 + 1, 2**62 - 1, 2**62, 2**62 + 1, 2**63 - 2, 2**63 - 1]
EDGE_FLOATS = ["0.0", "1.0", "0.5", "0.1", "0.2", "0.3", "2.5", "-1.5", "3.14159", "1e10", "1e15", "1e16", "1e21", "1e-7", "1.5e22",
               "5e-324", "9007199254740993.0", "9.3e18", "123456789.123456789", "100.0", "7.0", "1e-300"]
STRS = ["", "a", "abc", "hello", "Hello World", "héllo", "x y z", "12", "-3.5", " pad "]


class G:
    def __init__(self, rng):
        self.r = rng
        self.n = 0
        self.funcs = []  # (name, [(pname, type)], ret)

    def tmp(self, p="v"):
        self.n += 1
        return f"{p}{self.n}"

    # ------------------------------------------------------------------ literals
    def int_lit(self):
        v = self.r.choice(EDGE_INTS) if self.r.random() < 0.7 else self.r.randint(-50, 50)
        if self.r.random() < 0.3:
            v = -v
        if v == -(2**63):
            return "(-9223372036854775807 - 1)"
        return f"({v})" if v < 0 else str(v)

    def small_lit(self):
        return str(self.r.randint(0, 6))

    def float_lit(self):
        s = self.r.choice(EDGE_FLOATS)
        if self.r.random() < 0.3:
            s = "-" + s if not s.startswith("-") else s[1:]
        return f"({s})" if s.startswith("-") else s

    def str_lit(self):
        s = self.r.choice(STRS)
        return '"' + s + '"'

    # ------------------------------------------------------------------ expressions
    def expr(self, t, d, env):
        r = self.r
        if t == "int":
            return self.int_expr(d, env)
        if t == "float":
            return self.float_expr(d, env)
        if t == "bool":
            return self.bool_expr(d, env)
        if t == "str":
            return self.str_expr(d, env)
        if t == "list":
            return self.list_expr(d, env)
        raise ValueError(t)

    def var(self, t, env):
        names = [n for n, ty in env if ty == t]
        return self.r.choice(names) if names else None

    def int_expr(self, d, env):
        r = self.r
        if d <= 0 or r.random() < 0.15:
            v = self.var("int", env) if r.random() < 0.6 else None
            return v or self.int_lit()
        k = r.random()
        a = lambda: self.int_expr(d - 1, env)
        if k < 0.40:
            op = r.choice(["+", "-", "*", "+", "-", "*", "//", "%"])
            return f"({a()} {op} {a()})"
        if k < 0.48:
            op = r.choice(["<<", ">>"])
            return f"({a()} {op} {r.choice([self.small_lit(), str(r.randint(0, 70)), a()])})"
        if k < 0.54:
            op = r.choice(["&&", "||", "^^"])
            return f"({a()} {op} {a()})"
        if k < 0.58:
            return f"(-{a()})"
        if k < 0.61:
            return f"abs({a()})"
        if k < 0.65:
            v = self.var("int", env)
            if v:
                return f"({v} ** {r.randint(0, 4)})"
            return f"({r.randint(2, 9)} ** {r.randint(0, 8)})"
        if k < 0.69:
            return f"int({self.float_expr(d - 1, env)})"
        if k < 0.70:
            return f"{self.str_expr(d - 1, env)}.{r.choice(['find(\"a\")', 'find(\"l\")', 'count(\"l\")', 'count(\"\")'])}"
        if k < 0.72:
            return f"length({self.str_expr(d - 1, env)})"
        if k < 0.76:
            return f"({self.float_expr(d - 1, env)} // {self.float_expr(d - 1, env)})"
        if k < 0.79:
            return f"{self.list_expr(d - 1, env)}[{r.choice([0, 1, 2, -1, -2, 3])}]"
        if k < 0.82:
            return f"!!{a()}"
        if k < 0.85:
            return f"int({self.bool_expr(d - 1, env)})"
        if k < 0.88:
            return f"ord({self.str_expr(d - 1, env)}[0])" if r.random() < 0.3 else f"max({a()}, {a()})"
        if k < 0.92:
            return f"min({a()}, {a()})"
        c = self.call("int", d, env)
        return c or self.int_lit()

    def float_expr(self, d, env):
        r = self.r
        if d <= 0 or r.random() < 0.2:
            v = self.var("float", env) if r.random() < 0.5 else None
            return v or self.float_lit()
        k = r.random()
        f = lambda: self.float_expr(d - 1, env)
        if k < 0.45:
            return f"({f()} {r.choice(['+', '-', '*', '/'])} {f()})"
        if k < 0.55:
            return f"({f()} {r.choice(['+', '-', '*', '/', '%'])} {self.int_expr(d - 1, env)})"
        if k < 0.65:
            return f"({self.int_expr(d - 1, env)} {r.choice(['+', '-', '*', '/'])} {f()})"
        if k < 0.72:
            return f"float({self.int_expr(d - 1, env)})"
        if k < 0.77:
            return f"(-{f()})"
        if k < 0.82:
            return f"({f()} % {f()})"
        if k < 0.86:
            return f"({self.int_expr(d - 1, env)} / {self.int_expr(d - 1, env)})"
        if k < 0.90:
            return f"abs({f()})"
        c = self.call("float", d, env)
        return c or self.float_lit()

    def bool_expr(self, d, env):
        r = self.r
        if d <= 0 or r.random() < 0.15:
            v = self.var("bool", env) if r.random() < 0.6 else None
            return v or r.choice(["true", "false"])
        k = r.random()
        if k < 0.30:
            op = r.choice(["<", ">", "<=", ">=", "===", "!==", "==", "!="])
            return f"({self.int_expr(d - 1, env)} {op} {self.int_expr(d - 1, env)})"
        if k < 0.42:
            op = r.choice(["<", ">", "<=", ">=", "===", "==", "!=", "!=="])
            return f"({self.float_expr(d - 1, env)} {op} {self.float_expr(d - 1, env)})"
        if k < 0.52:
            op = r.choice(["<", ">", "<=", ">=", "==", "!="])
            return f"({self.int_expr(d - 1, env)} {op} {self.float_expr(d - 1, env)})"
        if k < 0.60:
            op = r.choice(["<", ">", "<=", ">=", "===", "!==", "==", "!="])
            return f"({self.str_expr(d - 1, env)} {op} {self.str_expr(d - 1, env)})"
        if k < 0.72:
            op = r.choice(["and", "or", "xor", "nand", "nor", "nxor"])
            return f"({self.bool_expr(d - 1, env)} {op} {self.bool_expr(d - 1, env)})"
        if k < 0.78:
            return f"(!{self.bool_expr(d - 1, env)})"
        if k < 0.84:
            return f"({self.int_expr(d - 1, env)} is in {self.list_expr(d - 1, env)})"
        if k < 0.88:
            return f"({self.str_expr(d - 1, env)} is in {self.str_expr(d - 1, env)})"
        if k < 0.92:
            return f"bool({self.int_expr(d - 1, env)})"
        c = self.call("bool", d, env)
        return c or "true"

    def str_expr(self, d, env):
        r = self.r
        if d <= 0 or r.random() < 0.25:
            v = self.var("str", env) if r.random() < 0.5 else None
            return v or self.str_lit()
        k = r.random()
        if k < 0.25:
            return f"({self.str_expr(d - 1, env)} + {self.str_expr(d - 1, env)})"
        if k < 0.35:
            return f"({self.str_expr(d - 1, env)} + {self.int_expr(d - 1, env)})"
        if k < 0.42:
            return f"({self.str_expr(d - 1, env)} + {self.float_expr(d - 1, env)})"
        if k < 0.50:
            return f"string({self.int_expr(d - 1, env)})"
        if k < 0.56:
            return f"string({self.float_expr(d - 1, env)})"
        if k < 0.62:
            return f"({self.str_expr(d - 1, env)} * {r.randint(-1, 3)})"
        if k < 0.70:
            return f"{self.str_expr(d - 1, env)}[{self.int_expr(0, env)}]" if r.random() < 0.2 else f"{self.str_expr(d - 1, env)}[{r.randint(-5, 5)}]"
        if k < 0.78:
            a, b = r.randint(-6, 8), r.randint(-6, 8)
            return f"{self.str_expr(d - 1, env)}[{a}..{b}]" if r.random() < 0.7 else f"{self.str_expr(d - 1, env)}[{a}..{b}..{r.randint(-1, 3)}]"
        if k < 0.85:
            return f'f"{{{self.int_expr(d - 1, env)}}}|{{{self.float_expr(d - 1, env)}}}|{{{self.str_expr(d - 1, env)}}}|{{{self.bool_expr(d - 1, env)}}}"'
        if k < 0.90:
            spec = r.choice([".2f", "8.3f", "<6", ">6", "05d", "x", ",", "e"])
            if spec in (".2f", "8.3f", "e"):
                return f'f"{{{self.float_expr(d - 1, env)}:{spec}}}"'
            if spec in ("<6", ">6"):
                return f'f"{{{self.str_expr(d - 1, env)}:{spec}}}"'
            return f'f"{{{self.int_expr(d - 1, env)}:{spec}}}"'
        if k < 0.94:
            return f"{self.str_expr(d - 1, env)}.{r.choice(['upper(false)', 'lower(false)', 'capitalize(false)', 'strip()'])}"
        c = self.call("str", d, env)
        return c or self.str_lit()

    def list_expr(self, d, env):
        r = self.r
        if d <= 0 or r.random() < 0.3:
            v = self.var("list", env) if r.random() < 0.6 else None
            return v or "[" + ", ".join(self.int_lit() for _ in range(r.randint(1, 4))) + "]"
        k = r.random()
        if k < 0.12:
            a, b = r.randint(-5, 5), r.randint(-5, 8)
            op = r.choice(["..", "...", ".."])
            st = r.choice(["", "", "..2", "..1", "..-1", "..0"])
            lo = r.choice(['', str(a)]) if st == "" else str(a)
            return f"{self.list_expr(d - 1, env)}[{lo}{op}{b}{st}]"
        if k < 0.24:
            f = r.choice(["x % 100 + {k}", "x % 7 * {k}", "{k} - x % 5", "x % 3"])
            f = f.format(k=r.randint(-3, 9))
            fl = r.choice(["", f" if x % {r.randint(2, 4)} === {r.randint(0, 1)}", f" if x > {r.randint(-3, 50)}"])
            return f"[{f} for x in {self.list_expr(d - 1, env)}{fl}]"
        if k < 0.35:
            return "[" + ", ".join(self.int_expr(0 if r.random() < 0.9 else d - 1, env) for _ in range(r.randint(1, 4))) + "]"
        if k < 0.5:
            return f"({self.list_expr(d - 1, env)} + {self.list_expr(d - 1, env)})"
        if k < 0.65:
            return f"({self.list_expr(d - 1, env)} * {r.randint(-1, 3)})"
        if k < 0.8:
            return f"{self.list_expr(d - 1, env)}.sorted()"
        return f"{self.list_expr(d - 1, env)}.reversed()"

    def call(self, ret, d, env):
        cands = [f for f in self.funcs if f[2] == ret]
        if not cands or d <= 0:
            return None
        name, params, _ = self.r.choice(cands)
        args = ", ".join(self.expr(t, d - 1, env) for _, t in params)
        return f"{name}({args})"

    # ------------------------------------------------------------------ statements
    def block(self, env, depth, ind, ret, loopvars=0):
        lines = []
        env = list(env)
        for _ in range(self.r.randint(1, 4)):
            lines += self.stmt(env, depth, ind, ret, loopvars)
        return lines

    def stmt(self, env, depth, ind, ret, loopvars):
        r = self.r
        pad = "   " * ind
        k = r.random()
        ints = [n for n, t in env if t == "int" and n.startswith("w")]  # assignable ints (locals)
        floats = [n for n, t in env if t == "float" and n.startswith("w")]
        if k < 0.18 or not (ints or floats):
            t = r.choice(["int", "int", "int", "float", "bool", "str"])
            name = self.tmp("w")
            e = self.expr(t, 2, env)
            if t == "int" and r.random() < 0.3:
                env.append((name, t))
                return [f"{pad}let {name} := {e}"]
            env.append((name, t))
            if t == "float":
                return [f"{pad}let {name}: float = {e}"]
            if t == "str":
                return [f"{pad}let {name}: str = {e}"]
            return [f"{pad}let {name}: {t} = {e}"]
        if k < 0.50 and ints:
            n = r.choice(ints)
            op = r.choice(["=", "+=", "-=", "*=", "//=", "%=", "<<=", ">>=", "=", "+=", "*="])
            return [f"{pad}{n} {op} {self.int_expr(2, env)}"]
        if k < 0.58 and floats:
            n = r.choice(floats)
            op = r.choice(["=", "+=", "-=", "*=", "/="])
            return [f"{pad}{n} {op} {self.float_expr(2, env)}"]
        if k < 0.64 and ints:
            return [f"{pad}{r.choice(ints)}{r.choice(['++', '--'])}"]
        lists = [n for n, t in env if t == "list" and n.startswith("w")]
        if k < 0.68 and not lists:
            name = self.tmp("w")
            env.append((name, "list"))
            return [f"{pad}let {name}: list[int] = [{', '.join(self.int_lit() for _ in range(r.randint(1, 4)))}]"]
        if k < 0.72 and lists:
            n = r.choice(lists)
            c = r.random()
            if c < 0.4:
                return [f"{pad}{n}.append({self.int_expr(1, env)})"]
            if c < 0.7:
                return [f"{pad}{n}[{r.choice(['0', '1', '-1', '5'])}] {r.choice(['=', '+=', '*='])} {self.int_expr(1, env)}"]
            if c < 0.85:
                return [f"{pad}{n}.sort()"]
            return [f"{pad}println({n}, length({n}), {n}.sum())"]
        if k < 0.75 and ints:
            sv = self.var("str", env)
            if sv:
                v = self.tmp("ch")
                return [f"{pad}for {v} in {sv} do: {{", f"{pad}   {r.choice(ints)} += ord({v})", f"{pad}}}"]
        if k < 0.78 and depth > 0:
            lines = [f"{pad}if {self.bool_expr(2, env)}: {{"] + self.block(env, depth - 1, ind + 1, ret) + [f"{pad}}}"]
            if r.random() < 0.5:
                lines[-1] = f"{pad}}} else: {{"
                lines += self.block(env, depth - 1, ind + 1, ret) + [f"{pad}}}"]
            return lines
        if k < 0.90 and depth > 0:
            v = self.tmp("lv")
            lo, hi = r.randint(-2, 3), r.randint(0, 9)
            step = r.choice(["", "", ", 2", ", 3"])
            e2 = env + [(v, "int")]
            body = self.block(e2, depth - 1, ind + 1, ret, loopvars + 1)
            extra = []
            if r.random() < 0.3:
                extra = [f"{pad}   if {self.bool_expr(1, e2)}: {{ {r.choice(['break', 'continue'])} }}"]
            return [f"{pad}for {v} in range({lo}, {hi}{step}) do: {{"] + extra + body + [f"{pad}}}"]
        if k < 0.95 and depth > 0:
            c = self.tmp("c")
            body = self.block(env, depth - 1, ind + 1, ret, loopvars + 1)
            return [f"{pad}let {c}: int = 0", f"{pad}while {c} < {r.randint(1, 6)} do: {{", f"{pad}   {c} += 1"] + body + [f"{pad}}}"]
        return [f"{pad}println({', '.join(self.expr(r.choice(['int', 'float', 'str', 'bool']), 2, env) for _ in range(r.randint(1, 3)))})"]

    def func(self, idx):
        r = self.r
        name = f"fn{idx}"
        ret = r.choice(["int", "int", "float", "bool", "str"])
        params = [(f"p{j}", r.choice(["int", "int", "float", "bool", "str"])) for j in range(r.randint(1, 3))]
        env = list(params)
        body = self.block(env, 2, 1, ret)
        # re-derive locals visible at the end: the block's declarations are not tracked outside, so end with an expression of the params
        if ret == "int" and r.random() < 0.4:
            final = f"return {self.int_expr(3, env)}"
        else:
            final = f"return {self.expr(ret, 3, env)}"
        self.funcs.append((name, params, ret))
        sig = ", ".join(f"{n}: {t}" for n, t in params)
        return [f"define function {name}({sig}) -> {ret}: {{"] + body + [f"   {final}", "}"]

    def program(self):
        r = self.r
        out = ["#mode=strict"]
        for i in range(r.randint(1, 4)):
            out += self.func(i)
        out.append("define function main() -> None: {")
        env = []
        # a few typed locals as inputs
        for _ in range(r.randint(2, 5)):
            t = r.choice(["int", "int", "float", "str", "bool", "list"])
            n = self.tmp("m")
            if t == "int":
                out.append(f"   let {n}: int = {self.int_lit()}")
            elif t == "float":
                out.append(f"   let {n}: float = {self.float_lit()}")
            elif t == "str":
                out.append(f"   let {n}: str = {self.str_lit()}")
            elif t == "bool":
                out.append(f"   let {n}: bool = {r.choice(['true', 'false'])}")
            else:
                out.append(f"   let {n}: list[int] = [{', '.join(self.int_lit() for _ in range(r.randint(0, 4)))}]" if False else f"   let {n}: list[int] = [{', '.join(self.int_lit() for _ in range(r.randint(1, 4)))}]")
            env.append((n, t))
        for _ in range(r.randint(6, 14)):
            t = r.choice(["int", "int", "int", "float", "bool", "str", "list"])
            e = self.expr(t, r.randint(2, 4), env)
            out.append(f"   try: {{ println({e}) }} catch Error as e do: {{ println(\"E\", e.message) }}")
        out += self.nested_checks()
        # a loop with accumulation near the int edge
        out += self.main_loop(env)
        out.append("}")
        return "\n".join(out) + "\n"

    def nested_checks(self):
        r = self.r
        w = [r.choice(STRS) for _ in range(r.randint(1, 4))]
        ws = "[" + ", ".join('"' + x.replace('"', '') + '"' for x in w) + "]"
        m = "[" + ", ".join("[" + ", ".join(str(r.randint(-9, 9)) for _ in range(r.randint(0, 3))) + "]" for _ in range(r.randint(1, 4))) + "]"
        a, b = r.randint(-4, 4), r.randint(-4, 6)
        n, q = self.tmp("ws"), self.tmp("mx")
        o = [f"   let {n}: list[str] = {ws}", f"   let {q}: list[list[int]] = {m}"]
        T = ["println({n}[{a}..{b}], length({n}))", "println({q}[{a}...{b}], length({q}))", "println({n}.reversed(), {q}.reversed())",
             'println([w + "!" for w in {n} if length(w) > {a}])', "println([x * 2 % 17 for row in {q} for x in row if x !== {a}])",
             "println([row for row in {q}])", "println([[x, length(row)] for row in {q} for x in row])",
             "println([c for c in {n}[0]])", "println([i for i in {a}..{b}..2])", "println([length(row) for row in {q}[{a}..{b}]])"]
        for t in r.sample(T, r.randint(3, 7)):
            o.append("   try: { " + t.format(n=n, q=q, a=a, b=b) + ' } catch Error as e do: { println("E", e.message) }')
        return o

    def main_loop(self, env):
        r = self.r
        acc = self.tmp("acc")
        start = r.choice(["0", "1", "9223372036854775000", "4611686018427387000", "-9223372036854775000"])
        op = r.choice(["+", "*", "-"])
        step = r.choice(["1", "3", "1000", "922337203685477", "7"])
        n = r.randint(3, 12)
        return [f"   let {acc}: int = {start}", "   try: {", f"      for i in range(0, {n}) do: {{ {acc} = {acc} {op} {step} }}",
                f"      println({acc})", "   } catch Error as e do: { println(\"E\", e.message) }"]


class GC:
    """Programs with classes (docs/strict-mode-log-s5.md): fields of every supported type, methods that call each other, single inheritance with
    overriding and super(), objects in lists, optional links (no cycles), aliasing, `$` copies, `===`, enums and switch."""
    FIELDS = [("fi", "int"), ("fj", "int"), ("ff", "float"), ("fb", "bool"), ("fs", "str"), ("fl", "list[int]"), ("fq", "list[float]")]

    def __init__(self, rng):
        self.r = rng
        self.n = 0

    def lit(self, t):
        r = self.r
        if t == "int":
            v = r.choice([0, 1, 2, 3, 7, 100, 2**31, 2**62, 2**63 - 1, -5, 3037000500]) if r.random() < 0.6 else r.randint(-9, 9)
            return f"({v})" if v < 0 else str(v)
        if t == "float":
            return r.choice(["0.0", "1.5", "2.0", "(-0.5)", "1e10", "0.1", "7.0"])
        if t == "bool":
            return r.choice(["true", "false"])
        if t == "str":
            return '"' + r.choice(["", "a", "xy", "héllo", "A b"]) + '"'
        if t == "list[int]":
            return "[" + ", ".join(self.lit("int") for _ in range(r.randint(0, 3))) + "]"
        if t == "list[float]":
            return "[" + ", ".join(self.lit("float") for _ in range(r.randint(0, 3))) + "]"
        raise ValueError(t)

    def program(self):
        r = self.r
        out = ["#mode=strict"]
        use_enum = r.random() < 0.5
        if use_enum:
            out += ["define class Mode: inherits Enum: {", "   #public:", "      let LOW", "      let MID = 5", "      let HIGH", "   #protected:", "   #private:", "}"]
        # node class with an optional link
        out += ["define class Node: {", "   #public:", "      let self.v: int = 0", "      let self.next: Node | None = None",
                "      define function __construct__(v: int) -> object: { self.v = v }",
                "      define function total() -> int: {", "         let t := self.v", "         let c: Node | None = self.next",
                "         while c is not None do: { t += c.v  c = c.next }", "         return t", "      }",
                "      define function __display__() -> str: { return f\"N{self.v}\" }", "   #protected:", "   #private:", "}"]
        nclass = r.randint(1, 3)
        classes = []  # (name, parent, fields)
        for ci in range(nclass):
            name = f"K{ci}"
            parent = classes[-1][0] if ci > 0 and r.random() < 0.7 else None
            pf = classes[-1][2] if parent else []
            own = r.sample(self.FIELDS, r.randint(1, 4))
            own = [f for f in own if f[0] not in [x[0] for x in pf]]
            if not own:
                own = [("fz%d" % ci, "int")]
            classes.append((name, parent, pf + own, own))
        for name, parent, allf, own in classes:
            out.append(f"define class {name}:" + (f" inherits {parent}:" if parent else "") + " {")
            out.append("   #public:")
            for fn, ft in own:
                out.append(f"      let self.{fn}: {ft} = {self.lit(ft)}")
            if r.random() < 0.5 and any(t == "list[int]" for _, t in allf) is False:
                pass
            # constructor: takes the first int-like own field
            ints = [fn for fn, ft in own if ft == "int"]
            params = ["k: int = 1"]
            out.append(f"      define function __construct__({', '.join(params)}) -> object: {{")
            if parent:
                out.append("         super().__construct__(k + 1)")
            for fn in ints[:1]:
                out.append(f"         self.{fn} = k * 2")
            out.append("      }")
            first_int = next((fn for fn, ft in allf if ft == "int"), None)
            out.append(f"      define function geti() -> int: {{ return {'self.' + first_int if first_int else '0'} }}")
            if first_int:
                out.append(f"      define function step(d: int) -> int: {{ self.{first_int} += d  return self.{first_int} }}")
            else:
                out.append("      define function step(d: int) -> int: { return d }")
            if parent and r.random() < 0.6:
                out.append("      define function tag() -> str: { return \"" + name + "\" + super().tag() }")
            else:
                out.append("      define function tag() -> str: { return \"" + name + "\" }")
            out.append("      define function desc() -> str: { return self.tag() + \":\" + string(self.geti()) }")
            if r.random() < 0.5:
                out.append("      define function __display__() -> str: { return \"<\" + self.desc() + \">\" }")
            if r.random() < 0.4 and first_int:
                out.append(f"      define function __plus__(o: {name}) -> {name}: {{ return {name}(self.geti() + o.geti()) }}")
            out.append("   #protected:")
            out.append("   #private:")
            out.append("}")
        # remove duplicate tag definitions for derived classes: a derived class overrides tag with super
        src = "\n".join(l for l in out if l != "")
        # derived classes override tag() calling super
        out2 = []
        cur = None
        for l in src.split("\n"):
            out2.append(l)
        out = out2
        out.append("define function pick(a: Node | None, b: Node) -> Node: {")
        out.append("   if a is not None: { return a }")
        out.append("   return b")
        out.append("}")
        out.append("define function main() -> None: {")
        names = [c[0] for c in classes]
        objs = []
        for i in range(r.randint(2, 4)):
            c = r.choice(names)
            v = f"o{i}"
            arg = r.choice(["", self.lit("int"), "k: " + self.lit("int")])
            out.append(f"   let {v} := {c}({arg})")
            objs.append((v, c))
        base = classes[0][0]
        # a list of the root class holding every instance of a class that descends from it (K0 is the root of the chain only when all derive)
        chain_ok = all(c[1] is not None for c in classes[1:]) and len(classes) > 0
        lst = None
        if chain_ok:
            out.append(f"   let lst: list[{base}] = [" + ", ".join(v for v, c in objs) + "]")
            lst = "lst"
        nodes = []
        for i in range(r.randint(2, 4)):
            nodes.append(f"nd{i}")
            out.append(f"   let nd{i} := Node({self.lit('int')})")

        def T(code):
            out.append("   try: { " + code + " } catch Error as e do: { println(\"E\", e.message) }")

        for _ in range(r.randint(8, 18)):
            v, c = r.choice(objs)
            k = r.randint(0, 11)
            allf = next(x for x in classes if x[0] == c)[2]
            fn, ft = r.choice(allf)
            if k == 0:
                T(f"println({v}.{fn})")
            elif k == 1:
                T(f"{v}.{fn} = {self.lit(ft)}")
            elif k == 2 and ft in ("int", "float", "str"):
                T(f"{v}.{fn} += {self.lit(ft)}")
            elif k == 3:
                w = f"al{self.n}"; self.n += 1
                v2, c2 = r.choice(objs)
                T(f"println({v}.desc(), {v}.step({self.lit('int')}), {v}.geti(), {v}.tag())")
            elif k == 4:
                w = f"al{self.n}"; self.n += 1
                out.append(f"   let {w} := {v}")
                T(f"{w}.step({self.lit('int')}) println({v}.geti(), {w}.geti(), {v} === {w})")
            elif k == 5:
                w = f"cp{self.n}"; self.n += 1
                out.append(f"   let {w} := ${v}")
                T(f"{w}.step(1) println({v}.geti(), {w}.geti(), {v} === {w}, {v} !== {w}, {v} == {w})")
            elif k == 6 and lst:
                T(f"println({lst}[{r.randint(-5, 5)}].desc(), length({lst}))")
            elif k == 7 and lst:
                T(f"for it in {lst} do: {{ it.step(1) }} println({lst})")
            elif k == 8 and lst:
                T(f"{lst}.append({v}) println(length({lst}), {lst}[-1] === {v})")
            elif k == 9:
                i = r.randint(0, len(nodes) - 1)
                j = r.randint(i + 1, len(nodes) - 1) if i + 1 < len(nodes) else None
                if j is not None:
                    T(f"{nodes[i]}.next = {nodes[j]} println({nodes[i]}.total(), {nodes[i]}.next)")
                else:
                    T(f"{nodes[i]}.next = None println({nodes[i]}.total(), {nodes[i]}.next is None)")
            elif k == 10:
                a, b = r.choice(nodes), r.choice(nodes)
                T(f"println(pick({a}.next, {b}), {a} === {b}, {a} is Node)")
            elif k == 11:
                T(f"println({v} is {c}, {v} is {base}, typeof({v}), {v})")
        if use_enum:
            m = r.choice(["Mode.LOW", "Mode.MID", "Mode.HIGH"])
            out.append(f"   let md: Mode = {m}")
            out.append("   for n in 0..4 do: {")
            out.append("      switch md: {")
            out.append("         case Mode.LOW then do: { md = Mode.MID  println(\"low\", n) }")
            out.append("         case Mode.MID then do: { md = Mode.HIGH  println(\"mid\", n) }")
            out.append("         case Mode.HIGH do: { println(\"high\", n)  break }")
            out.append("         default do: { break }")
            out.append("      }")
            out.append("   }")
        out.append("}")
        return "\n".join(l for l in out if l != "") + "\n"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--count", type=int, default=100)
    ap.add_argument("--out", required=True)
    ap.add_argument("--classes", action="store_true", help="generate class programs (stage S5)")
    ap.add_argument("--ymm", help="drop programs the checker refuses or the native backend does not take")
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)
    kept = dropped = 0
    reasons = {}
    for i in range(a.count):
        rng = random.Random(a.seed * 1000003 + i)
        src = (GC(rng) if a.classes else G(rng)).program()
        name = os.path.join(a.out, f"{'fc' if a.classes else 'fz'}_{a.seed}_{i}.ymm")
        with open(name, "w") as f:
            f.write(src)
        if a.ymm:
            p = subprocess.run([os.path.abspath(a.ymm), "--emit-cpp", "--strict-report", os.path.basename(name), "-o", os.devnull], cwd=a.out, capture_output=True, text=True)
            rep = [l for l in p.stderr.split("\n") if l.startswith("strict-native")]
            if not rep or "yes" not in rep[0]:
                dropped += 1
                key = rep[0][:90] if rep else (next((l for l in p.stderr.split("\n") if l.startswith("error")), "?")[:90])
                reasons[key] = reasons.get(key, 0) + 1
                os.remove(name)
                continue
        kept += 1
    print(f"seed {a.seed}: kept {kept}, dropped {dropped}", file=sys.stderr)
    for k, v in sorted(reasons.items(), key=lambda kv: -kv[1])[:8]:
        print(f"   {v:4d} {k}", file=sys.stderr)


if __name__ == "__main__":
    main()
