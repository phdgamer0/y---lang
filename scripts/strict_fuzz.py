#!/usr/bin/env python3
"""Seeded generator of random `#mode=strict` programs inside the subset of the native backend (docs/strict-mode-log-s3.md).

usage: strict_fuzz.py --seed N --count K --out DIR [--ymm build/release/ymm]

Every program has a few typed functions (int, float, bool and str values, loops, calls between the functions) and a main that prints
checkpoints, each inside its own try/catch so one error does not hide the next. Values are chosen near the int and float edges.
With --ymm a program the strict checker refuses, or the native backend would not take, is dropped (and counted).
Run the checker on DIR: scripts/transpile_check.py --ymm build/release/ymm -j 3 DIR (VM output against native output)."""
import re, argparse, os, random, subprocess, sys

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


class GE:
    """Programs with custom error classes, `T | None` scalars, enum helpers, fields made by constructors and list[str] fields (docs/strict-mode-log-s6.md)."""
    BUILTIN = ["Error", "ValueError", "KeyError", "RuntimeError"]

    def __init__(self, rng):
        self.r = rng
        self.n = 0

    def ilit(self):
        r = self.r
        v = r.choice([0, 1, 2, 3, 7, 100, 2**31, -5, -1]) if r.random() < 0.7 else r.randint(-9, 9)
        return f"({v})" if v < 0 else str(v)

    def slit(self):
        return '"' + self.r.choice(["", "a", "xy", "héllo", "A b", "it"]) + '"'

    def handler(self, t, names, errs):
        r = self.r
        h = r.choice(['println("h", e.message, e.code)', 'println("h", e.message)', 'println("h", e.code, e.line > 0, e.col > 0)', 'println("h", e, string(e), typeof(e), f"<{e}>")'])
        if t in names and r.random() < 0.4:
            c = next(x for x in errs if x[0] == t)
            if c[2] == "extra":
                h = f'println("x", e.extra{t[2:]}, e.notes{t[2:]}, e.message)'
        return h

    def program(self):
        r = self.r
        out = ["#mode=strict"]
        nerr = r.randint(1, 3)
        base = r.choice(self.BUILTIN)
        errs = []  # (name, parent, kind)
        withctor = r.random() < 0.7  # a chain either has a constructor in every class or in none
        for i in range(nerr):
            par = errs[-1] if i > 0 and r.random() < 0.75 else None
            if not withctor:
                kind = "plain"
            else:
                kind = r.choice(["msg", "msgcode", "extra"]) if par is None else r.choice(["msg", "extra"])
            errs.append((f"Er{i}", par[0] if par else None, kind))
        for name, par, kind in errs:
            out.append(f"define class {name}: inherits {par if par else base}: {{")
            out.append("   #public:")
            if kind == "extra":
                out.append(f"      let self.extra{name[2:]}: int = 3")
                out.append(f"      let self.notes{name[2:]}: list[str] = []")
            if kind != "plain":
                if par is None:
                    if kind == "msgcode":
                        out.append('      define function __construct__(m: str, c: int = 9) -> object: { super().__construct__(m + "!", c) }')
                    elif kind == "extra":
                        out.append("      define function __construct__(m: str) -> object: { super().__construct__(m)  self.extra" + name[2:] + " += length(m) }")
                    else:
                        out.append('      define function __construct__(m: str) -> object: { super().__construct__("<" + m + ">") }')
                else:
                    out.append('      define function __construct__(m: str) -> object: { super().__construct__(m + "/' + name + '") }')
            if r.random() < 0.4:
                out.append('      define function who() -> str: { return "' + name + ':" + self.message }')
            if r.random() < 0.25:
                out.append('      define function __display__() -> str: { return "[' + name + ']" }')
            out.append("   #protected:")
            out.append("   #private:")
            out.append("}")
        out += ["define class Cell: {", "   #public:",
                "      let self.items: list[str] = []",
                "      define function __construct__(tag: str) -> object: {",
                "         let self.tag: str = tag",
                "         let self.n: int = 0",
                "         let self.opt: int | None = None",
                "      }",
                "      define function add(s: str) -> None: { self.items.append(s)  self.n += 1 }",
                "      define function find(i: int) -> int | None: { return i * 2 if i < self.n else None }",
                "   #protected:", "   #private:", "}"]
        tone = r.random() < 0.5
        if tone:
            out += ["define class Tone: inherits Enum: {", "   #public:", "      let LOW", "      let MID = 5", "      let HIGH", "   #protected:", "   #private:", "}"]
        out.append("define function risky(n: int) -> int: {")
        for i, (name, par, kind) in enumerate(errs):
            out.append(f'   if n === {i}: {{ throw {name}("m{i}") }}')
        out.append('   if n === 90: { throw ValueError, "plainvalue" }')
        out.append('   if n === 91: { throw ' + errs[0][0] + ', "comma" }')
        out.append("   return n * 3")
        out.append("}")
        out.append("define function maybe(n: int) -> int | None: { return n // 2 if n % 2 === 0 else None }")
        out.append('define function lab(s: str | None, d: str = "-") -> str: { return d if s is None else s + "!" }')
        out.append("define function main() -> None: {")
        names = [e[0] for e in errs]

        def T(code, catches=None):
            c = catches or ["Error"]
            parts = []
            for i, t in enumerate(c):
                last = i == len(c) - 1
                parts.append(f"catch {t} as e{'' if last else ' then'} do: {{ {self.handler(t, names, errs)} }}")
            out.append("   try: { " + code + " } " + " ".join(parts))

        for _ in range(r.randint(8, 16)):
            k = r.randint(0, 12)
            v = r.choice([0, 1, 2, 3, 4, 90, 91, -1])
            if k == 0:
                T(f"println(risky({v}))", [r.choice(names), "Error"])
            elif k == 1:
                T(f"println(risky({v}))", [r.choice(names + ["ValueError", "Error"])])
            elif k == 2:
                T(f"println(risky({v}), risky({r.choice([0, 5])}))", ["ValueError", r.choice(names), "Error"])
            elif k == 3:
                out.append("   try: {")
                out.append(f"      println(risky({v}))")
                out.append("   } catch " + r.choice(names) + " as e then do: {")
                out.append('      println("caught", e.message, e.code)')
                out.append('   } catch Error as e2 do: { println("outer", e2.message) }')
            elif k == 4:
                out.append("   try: {")
                out.append(f'      try: {{ println(risky({v})) }} catch {r.choice(names)} as e do: {{ println("inner", e.message) throw e }}')
                out.append('   } catch Error as e2 do: { println("outer", e2.message, e2.line > 0) }')
            elif k == 5:
                w = f"c{self.n}"; self.n += 1
                out.append(f"   let {w} := Cell({self.slit()})")
                out.append(f"   {w}.add({self.slit()})")
                out.append(f"   {w}.add({self.slit()})")
                out.append(f"   println({w}.items, {w}.tag, {w}.n, {w}.opt, {w}.find({r.randint(0, 3)}), {w}.find(-1))")
                out.append(f"   {w}.opt = {self.ilit()}")
                out.append(f"   println({w}.opt, {w}.opt === {self.ilit()}, {w}.opt is None)")
            elif k == 6:
                x = f"o{self.n}"; self.n += 1
                out.append(f"   let {x}: int | None = maybe({self.ilit()})")
                out.append(f'   if {x} is not None: {{ println({x} + 1, {x} * 2) }} else: {{ println("none", {x}) }}')
                out.append(f"   {x} = {r.choice(['None', self.ilit()])}")
                out.append(f'   println({x}, {x} === None, {x} !== None, {x} is None, f"v={{{x}}}", bool({x}))')
            elif k == 7:
                x = f"s{self.n}"; self.n += 1
                out.append(f"   let {x}: str | None = {r.choice(['None', self.slit()])}")
                out.append(f"   println({x}, lab({x}), lab(None), lab({x}, {self.slit()}))")
                out.append(f'   if {x} is not None: {{ println(length({x}), {x} + "?") }}')
            elif k == 8:
                x = f"f{self.n}"; self.n += 1
                out.append(f"   let {x}: float | None = {r.choice(['None', '1.5', '0.0', '2'])}")
                out.append(f"   println({x}, {x} === 2.0, {x} === None)")
                out.append(f"   let b{x}: bool | None = {r.choice(['None', 'true', 'false'])}")
                out.append(f"   println(b{x}, b{x} === true, b{x} is None)")
            elif k == 9 and tone:
                m = r.choice(["Tone.LOW", "Tone.MID", "Tone.HIGH"])
                out.append(f'   println(Tone.name({m}), Tone.names(), Tone.values(), Tone.has({r.choice([0, 1, 5, 6])}), Tone.count(), Tone.value({r.choice(chr(34) + "LOW" + chr(34) + "," + chr(34) + "HIGH" + chr(34))}))'.replace('Tone.value(L', 'Tone.value("L').replace('Tone.value(H', 'Tone.value("H') if False else f'   println(Tone.name({m}), Tone.names(), Tone.values(), Tone.has({r.choice([0, 1, 5, 6])}), Tone.count(), Tone.value({r.choice(["\"LOW\"", "\"HIGH\""])}))')
                T(f"println(Tone.name({r.choice([0, 3, 5, 7])}))")
                T(f"println(Tone.value({r.choice(['\"MID\"', '\"NO\"'])}))")
            elif k == 10:
                n = r.choice(names)
                T(f'let q := {n}("qq") q.message = "edited" println(q.message, q.code, q.line) throw q')
            elif k == 11:
                n = r.choice(names)
                out.append(f'   let er{self.n} := {n}("obj")')
                T(f'println(er{self.n}, er{self.n} === {n}("obj"), er{self.n} is {n}, er{self.n}.message, er{self.n}.code, er{self.n}.line, er{self.n}.col)')
                self.n += 1
            elif k == 12:
                n = r.choice(names)
                out.append(f'   let el{self.n}: list[{n}] = [{n}("l1"), {n}("l2")]')
                out.append(f"   println(el{self.n}, length(el{self.n}))")
                self.n += 1
        if r.random() < 0.5:
            out.append("   println(risky(" + str(r.choice([0, 1, 90])) + "))")
        out.append("}")
        return "\n".join(l for l in out if l != "") + "\n"


class GD:
    """Dict programs (stage S7): random insert / update / delete / copy / loop sequences over dict[int|str, int|float|bool|str]; the
    printed text shows the hash order, so one difference in bucket policy shows at once."""
    VT = {"int": ("int", lambda r: str(r.choice([0, 1, -1, 7, 100, 2**40, -2**40, 2**62])), "0"),
          "float": ("float", lambda r: r.choice(["0.0", "1.5", "-2.25", "1e10", "3.0"]), "0.5"),
          "bool": ("bool", lambda r: r.choice(["true", "false"]), "false"),
          "str": ("str", lambda r: r.choice(['""', '"a"', '"x y"', '"q"']), '""')}

    def __init__(self, rng):
        self.r = rng

    def key(self, kt, wide):
        r = self.r
        if kt == "int":
            return str(r.choice([r.randint(-5, 40), r.randint(0, 10**6), r.randint(-2**40, 2**40), r.choice([0, 1, 7, 8, 16, 53, 97, 193, 389])]) if wide else r.randint(0, 12))
        pool = ["a", "b", "c", "d", "e", "ab", "ba", "key", "Key", "x1", "x2", "hello", "world", "", " ", "zz"]
        s = r.choice(pool) if not wide else r.choice(pool) + str(r.randint(0, 200))
        return '"' + s + '"'

    def program(self):
        r = self.r
        out = ["#mode=strict", "~ generated: dicts"]
        specs = []
        for n in range(r.randint(1, 3)):
            kt, vt = r.choice(["int", "str"]), r.choice(list(self.VT))
            specs.append((f"d{n}", kt, vt))
        kinds = {s[0]: s for s in specs}
        # helper functions: a by-value parameter (a callee's change is lost), a reference parameter, a returned dict
        helpers = []
        for (name, kt, vt) in specs[:1]:
            tname = f"dict[{kt}, {vt}]"
            k1, v1 = self.key(kt, False), self.VT[vt][1](r)
            out.append(f"define function byval(d: {tname}) -> int: {{\n   d[{k1}] = {v1}\n   return length(d)\n}}")
            out.append(f"define function byref(@d: {tname}) -> None: {{\n   d[{k1}] = {v1}\n}}")
            out.append(f"define function find(d: {tname}, k: {kt}) -> {vt} | None: {{\n   return d.get(k)\n}}")
            helpers.append((name, kt, vt))
        out.append("define function main() -> None: {")
        L = out.append
        for (name, kt, vt) in specs:
            L(f"   let {name}: dict[{kt}, {vt}] = {{}}")
        L("   let acc := 0")
        copies = 0
        for step in range(r.randint(8, 24)):
            name, kt, vt = r.choice(specs)
            op = r.choice(["ins", "ins", "ins", "bulk", "del", "upd", "print", "iter", "get", "has", "copy", "len", "keys", "call", "clear", "err"])
            wide = r.random() < 0.5
            if op == "ins":
                L(f"   {name}[{self.key(kt, wide)}] = {self.VT[vt][1](r)}")
            elif op == "bulk":
                n = r.randint(5, 70)
                if kt == "int":
                    kexp = f"i * {r.choice([1, 3, 7, 8, 64, 1000, 12345])} - {r.randint(0, 50)}"
                else:
                    kexp = f'"k" + string(i * {r.choice([1, 3, 7, 11])})'
                L(f"   for i in 0..{n} do: {{ {name}[{kexp}] = {self.VT[vt][1](r)} }}")
            elif op == "del":
                k = self.key(kt, wide)
                L(f"   try: {{ delete {name}[{k}] }} catch KeyError as e do: {{ println(e) }}")
            elif op == "upd":
                k = self.key(kt, False)
                if vt == "int":
                    L(f"   try: {{ {name}[{k}] += {r.choice(['1', '-3', '2**20'])} }} catch Error as e do: {{ println(e) }}")
                elif vt == "str":
                    L(f'   try: {{ {name}[{k}] += "z" }} catch Error as e do: {{ println(e) }}')
                else:
                    L(f"   try: {{ {name}[{k}] = {self.VT[vt][1](r)} }} catch Error as e do: {{ println(e) }}")
            elif op == "print":
                L(f"   println({name}, length({name}))")
            elif op == "iter":
                L(f"   for k, v in {name} do: {{ println(k, v) }}" if r.random() < 0.5 else f"   for k in {name} do: {{ acc += length(string(k)) }}")
                L("   println(acc)")
            elif op == "get":
                k = self.key(kt, wide)
                L(f"   println({name}.get({k}), {name}.get({k}, {self.VT[vt][1](r)}))")
            elif op == "has":
                k = self.key(kt, wide)
                L(f"   println({k} is in {name}, {k} is not in {name})")
            elif op == "copy":
                copies += 1
                L(f"   let c{copies} := {name}")
                L(f"   c{copies}[{self.key(kt, wide)}] = {self.VT[vt][1](r)}")
                L(f"   println(c{copies}, {name}, length(c{copies}) - length({name}))")
                L(f"   let s{copies} := ${name}")
                L(f"   s{copies}[{self.key(kt, wide)}] = {self.VT[vt][1](r)}")
                L(f"   println(s{copies})")
            elif op == "len":
                L(f"   println(length({name}), {name} ? 1 : 2)" if False else f"   if {name}: {{ println(\"has\", length({name})) }} else: {{ println(\"empty\") }}")
            elif op == "keys":
                L(f"   println({name}.keys(), {name}.values())")
            elif op == "call" and helpers and name == helpers[0][0]:
                L(f"   println(byval({name}), {name})")
                L(f"   byref(@{name})")
                L(f"   println({name})")
                L(f"   let m{step}: dict[{kt}, {vt}] = {{{self.key(kt, False)}: {self.VT[vt][1](r)}, {self.key(kt, False)}: {self.VT[vt][1](r)}}}")
                L(f"   println(m{step}, find({name}, {self.key(kt, wide)}))")
            elif op == "clear":
                if r.random() < 0.3:
                    L(f"   {name}.clear()")
            elif op == "err":
                k = self.key(kt, wide)
                L(f"   try: {{ println({name}[{k}]) }} catch KeyError as e do: {{ println(e, e.line, e.col) }}")
        for (name, _, _) in specs:
            L(f"   println({name})")
        L("}")
        return "\n".join(out) + "\n"


class GT:
    """Tuple and set programs (stage S7): tuple literals of int / float / bool / str (and nested), index (also negative), unpacking, printing,
    ===, ==, ordering by the first element, tuples through functions; set literals in any order with hash-order printing, `is in`, copies."""
    SC = {"int": lambda r: str(r.choice([0, 1, -1, 7, 100, 2**40, -2**40, 2**62, 5])),
          "float": lambda r: r.choice(["0.0", "-0.0", "1.5", "-2.25", "1e10", "3.0", "0.1"]),
          "bool": lambda r: r.choice(["true", "false"]),
          "str": lambda r: r.choice(['""', '"a"', '"x y"', '"q\\"z"', '"héllo"'])}

    def __init__(self, rng):
        self.r = rng

    def ttype(self, depth=0):
        r = self.r
        n = r.randint(1, 4)
        return [("tuple", self.ttype(depth + 1)) if depth < 1 and r.random() < 0.15 else r.choice(list(self.SC)) for _ in range(n)]

    def tname(self, t):
        return "tuple[" + ", ".join(self.tname(x[1]) if isinstance(x, tuple) else x for x in t) + "]"

    def tlit(self, t):
        return "(" + ", ".join(self.tlit(x[1]) if isinstance(x, tuple) else self.SC[x](self.r) for x in t) + (",)" if len(t) == 1 else ")")

    def program(self):
        r = self.r
        out = ["#mode=strict", "~ generated: tuples and sets"]
        types = [self.ttype() for _ in range(r.randint(1, 3))]
        for n, t in enumerate(types):
            nm = self.tname(t)
            out.append(f"define function mk{n}() -> {nm}: {{\n   return {self.tlit(t)}\n}}")
            out.append(f"define function id{n}(t: {nm}) -> {nm}: {{\n   return t\n}}")
        out.append("define function main() -> None: {")
        L = out.append
        for step in range(r.randint(6, 18)):
            n = r.randrange(len(types))
            t, nm = types[n], self.tname(types[n])
            op = r.choice(["print", "idx", "unpack", "cmp", "eq", "call", "len", "assign", "set", "str"])
            if op == "print":
                L(f"   let a{step}: {nm} = {self.tlit(t)}")
                L(f"   println(a{step}, typeof(a{step}))")
            elif op == "idx":
                i = r.randrange(len(t))
                neg = r.random() < 0.4
                L(f"   let a{step}: {nm} = {self.tlit(t)}")
                L(f"   println(a{step}[{i - len(t) if neg else i}])")
            elif op == "unpack" and all(not isinstance(x, tuple) for x in t) and len(t) > 1:
                names = ", ".join(f"u{step}_{k}" for k in range(len(t)))
                L(f"   let {names} = mk{n}()")
                L(f"   println({names})")
            elif op == "cmp":
                x, y = self.tlit(t), self.tlit(t)
                if not isinstance(t[0], tuple):
                    o = r.choice(["<", "<=", ">", ">="])
                    L(f"   println({x} {o} {y}, {x} {r.choice(['<', '>'])} {y})")
            elif op == "eq":
                L(f"   let b{step}: {nm} = mk{n}()")
                L(f"   println(b{step} === {self.tlit(t)}, b{step} !== {self.tlit(t)}, b{step} == {self.tlit(t)}, b{step} != {self.tlit(t)}, b{step} === id{n}(b{step}))")
            elif op == "call":
                L(f"   println(id{n}({self.tlit(t)}), length(mk{n}()))")
            elif op == "len":
                L(f"   println(length({self.tlit(t)}), {self.tlit(t)} ? 1 : 2)" if False else f"   if mk{n}(): {{ println(\"t\") }} else: {{ println(\"f\") }}")
            elif op == "assign":
                L(f"   let c{step} := mk{n}()")
                L(f"   c{step} = {self.tlit(t)}")
                L(f"   println(c{step})")
            elif op == "set":
                kt = r.choice(["int", "str"])
                items = [self.SC[kt](r) if kt == "str" else str(r.choice([r.randint(-5, 30), r.randint(0, 10**5), r.randint(-2**40, 2**40)])) for _ in range(r.randint(1, 25))]
                L(f"   let s{step}: set[{kt}] = {{{', '.join(items)}}}")
                probe = items[0] if r.random() < 0.6 else (self.SC[kt](r) if kt == "str" else "12345")
                L(f"   println(s{step}, length(s{step}), {probe} is in s{step}, {probe} is not in s{step}, $s{step})")
                L(f"   let t{step} := s{step}")
                L(f"   println(t{step}, typeof(t{step}))")
            elif op == "str":
                L(f"   println(string({self.tlit(t)}), f\"{{{self.tlit(t)}}}\")")
        L("}")
        return "\n".join(out) + "\n"


class GN:
    """Stage S8 programs: lists of tuples (append, index, loops with unpacking, sorts, `is in`, dict items), lambdas and function values (passed to
    built-in methods and to functions), `int | float` arithmetic (with BigInts, floats, errors), dict / set comprehensions, set add / remove / loops."""
    NUMS = ["0", "1", "-1", "7", "-7", "2", "3", "1000", "9223372036854775807", "-9223372036854775807", "2.5", "-0.5", "0.0", "-0.0", "1e10", "3.0", "0.1"]
    STRS = ['"a"', '"bb"', '"zed"', '"x y"', '"kiwi"', '"fig"', '"apple"', '"pear"']

    def __init__(self, rng):
        self.r = rng

    def ilist(self, n=None):
        r = self.r
        return "[" + ", ".join(str(r.choice([r.randint(-9, 30), r.randint(-100, 100), 0, 1, 2**33])) for _ in range(n if n is not None else r.randint(1, 8))) + "]"

    def program(self):
        r = self.r
        out = ["#mode=strict", "~ generated: stage S8", "let gk: int = %d" % r.randint(1, 9)]
        out.append("define function applyf(f: function[(int) -> int], x: int) -> int: { return f(x) }")
        out.append("define function addk(a: int) -> int: { return a + gk }")
        out.append("define function sq(a: int) -> int: { return a * a }")
        out.append("define function isodd(a: int) -> bool: { return a % 2 === 1 }")
        out.append("define function numop(a: int | float, b: int | float) -> int | float: { return a - b }")
        out.append("define function half(a: int | float) -> int | float: { return a / 2 if a > 100 else a }")
        out.append("define function main() -> None: {")
        L = out.append
        for step in range(r.randint(5, 14)):
            k = r.choice(["lt", "lt2", "lam", "lam2", "num", "num", "num2", "comp", "set", "items", "fv"])
            s = str(step)
            if k == "lt":
                tt = r.choice([("int", "str"), ("int", "float"), ("str", "int"), ("float", "str")])
                def lit(t):
                    return str(r.choice([r.randint(-5, 9), 100, 2**40])) if t == "int" else r.choice(self.STRS) if t == "str" else r.choice(["1.5", "-2.25", "0.0", "3.0"])
                items = [f"({lit(tt[0])}, {lit(tt[1])})" for _ in range(r.randint(1, 5))]
                nm = f"tuple[{tt[0]}, {tt[1]}]"
                L(f"   let lt{s}: list[{nm}] = [{', '.join(items)}]")
                L(f"   lt{s}.append(({lit(tt[0])}, {lit(tt[1])}))")
                L(f"   println(lt{s}, length(lt{s}), lt{s}[0], lt{s}[-1], lt{s}[0][1])")
                L(f"   for a{s}, b{s} in lt{s} do: {{ println(a{s}, b{s}) }}")
                L(f"   for e{s} in lt{s} do: {{ println(e{s}) }}")
                L(f"   println({items[0]} is in lt{s}, ({lit(tt[0])}, {lit(tt[1])}) is not in lt{s})")
                L(f"   println(lt{s}.sorted(), lt{s}.reversed(), lt{s}.copy(), lt{s} === lt{s}.copy(), lt{s} + lt{s})")
                L(f"   lt{s}.reverse()")
                L(f"   println(lt{s}.first(), lt{s}.last(), lt{s}[0..2])")
                if r.random() < 0.5:
                    L(f"   let pp{s} := lt{s}.pop()")
                    L(f"   println(pp{s}, lt{s})")
            elif k == "lt2":
                L(f"   let xs{s}: list[int] = {self.ilist()}")
                L(f"   println(xs{s}.pairs(), xs{s}.zip(xs{s}.reversed()), xs{s}.pairs().take(2))")
                L(f"   println([(x, x * 2) for x in range(0, 6) if x > 1], [e[0] % 5 for e in xs{s}.pairs()])")
                L(f"   let pr{s}: list[tuple[int, int]] = xs{s}.pairs()")
                L(f"   pr{s}.sort_by(define lambda function(e: tuple[int, int]) -> int: {{ return -e[0] }})")
                L(f"   println(pr{s})")
                L(f"   if length(xs{s}) > 1: {{ println(xs{s}.pairs().max_by(define lambda function(e: tuple[int, int]) -> int: {{ return e[1] }})) }}")
            elif k == "lam":
                a, b = r.randint(-5, 9), r.randint(-9, 9)
                big = r.random() < 0.2
                L(f"   let f{s} := define lambda function(a: int) -> int: {{ return a * {3000000000 if big else a} + {b} + gk }}")
                L(f"   let g{s}: function[(int) -> int] = define lambda function(a: int) -> int: {{ return a - {b} }}")
                L(f"   println(f{s}({r.randint(-5, 20)}), g{s}(gk), applyf(f{s}, {r.randint(0, 6)}), applyf(g{s}, 2), applyf(sq, 7), applyf(addk, 1))")
                L(f"   println(f{s}, g{s}, addk, typeof(f{s}))")
            elif k == "lam2":
                L(f"   let ys{s}: list[int] = {self.ilist()}")
                L(f"   println(ys{s}.map(sq), ys{s}.map(define lambda function(n: int) -> int: {{ return n * 2 + gk }}), ys{s}.select(isodd), ys{s}.fold(0, define lambda function(acc: int, n: int) -> int: {{ return acc + n }}))")
                L(f"   println(ys{s}.map(define lambda function(n: int) -> str: {{ return string(n) + \"!\" }}), ys{s}.map(define lambda function(n: int) -> bool: {{ return n > 3 }}), ys{s}.map(define lambda function(n: int) -> float: {{ return n / 4 }}))")
                L(f"   ys{s}.sort_by(define lambda function(n: int) -> int: {{ return -n }})")
                L(f"   println(ys{s}, ys{s}.find(define lambda function(n: int) -> bool: {{ return n > 2 }}))")
            elif k == "num":
                a, b = r.choice(self.NUMS), r.choice(self.NUMS)
                L(f"   let na{s}: int | float = {a}")
                L(f"   let nb{s}: int | float = {b}")
                for op in r.sample(["+", "-", "*", "/", "//", "%", "<", "<=", ">", ">=", "===", "!==", "==", "!="], r.randint(3, 8)):
                    L(f"   try: {{ println(na{s} {op} nb{s}) }} catch Error as e{s} do: {{ println(\"E\", e{s}.message) }}")
                L(f"   try: {{ println(-na{s}, !na{s}, na{s} ** 2, numop(na{s}, nb{s}), half(nb{s}), f\"{{na{s}}}|{{nb{s}:>6}}\") }} catch Error as e{s}b do: {{ println(\"E\", e{s}b.message) }}")
            elif k == "num2":
                L(f"   let nl{s}: list[int | float] = [{', '.join(r.choice(self.NUMS) for _ in range(r.randint(1, 5)))}]")
                L(f"   nl{s}.append(numop(1, 2.5))")
                L(f"   nl{s}.append({r.choice(self.NUMS)})")
                L(f"   println(nl{s}, length(nl{s}), nl{s}[0], nl{s}[-1], nl{s}.pop(), nl{s} === nl{s}.copy())")
                L(f"   let acc{s}: int | float = 0")
                L(f"   for x{s} in nl{s} do: {{ try: {{ acc{s} = acc{s} + x{s} * 2 }} catch Error as e{s} do: {{ println(\"E\") }} }}")
                L(f"   println(acc{s}, nl{s}.map(define lambda function(v: int | float) -> int | float: {{ return v * 2 }}))")
            elif k == "comp":
                L(f"   let cw{s}: list[str] = [{', '.join(r.choice(self.STRS) for _ in range(r.randint(1, 7)))}]")
                L(f"   let cx{s}: list[int] = {self.ilist()}")
                L(f"   println({{w: length(w) for w in cw{s}}}, {{x % 5: x for x in cx{s} if x !== 0}}, {{length(w) for w in cw{s}}}, {{x % 7 for x in cx{s}}})")
                L(f"   let cd{s}: dict[str, int] = {{w: length(w) for w in cw{s}}}")
                L(f"   println({{k: v for k, v in cd{s}}}, {{v: k for k, v in cd{s}}}, {{x: y for x in [1, 2] for y in [3, 4]}})")
            elif k == "set":
                kt = r.choice(["int", "str"])
                items = [str(r.randint(-5, 40)) if kt == "int" else r.choice(self.STRS) for _ in range(r.randint(1, 8))]
                L(f"   let st{s}: set[{kt}] = {{{', '.join(items)}}}")
                for _ in range(r.randint(1, 6)):
                    v = str(r.randint(-5, 400)) if kt == "int" else r.choice(self.STRS)
                    op = r.choice(["add", "add", "discard", "remove"])
                    if op == "remove":
                        L(f"   try: {{ st{s}.remove({v}) }} catch KeyError as e{s} do: {{ println(e{s}.message, e{s}.line, e{s}.col) }}")
                    else:
                        L(f"   st{s}.{op}({v})")
                L(f"   println(st{s}, length(st{s}))")
                L(f"   for z{s} in st{s} do: {{ println(z{s}) }}")
                if kt == "int":
                    L(f"   for z{s} in st{s} do: {{ if z{s} < 50: {{ st{s}.add(z{s} % 7 + 1000) }} }}")
                    L(f"   println(st{s})")
            elif k == "items":
                L(f"   let dd{s}: dict[str, int] = {{{', '.join(f'{r.choice(self.STRS)}: {r.randint(-3, 99)}' for _ in range(r.randint(1, 8)))}}}")
                L(f"   println(dd{s}.items(), length(dd{s}.items()), dd{s}.items()[0])")
                L(f"   for k{s}, v{s} in dd{s}.items() do: {{ println(k{s}, v{s}) }}")
                L(f"   println(dd{s}.items().sorted(), dd{s}.items().reversed())")
            elif k == "fv":
                L(f"   let fn{s}: function[(int) -> bool] = isodd")
                L(f"   let fg{s}: function[(int) -> int] = sq")
                L(f"   println(fn{s}({r.randint(0, 9)}), fg{s}({r.randint(-9, 9)}), fn{s}, fg{s}, typeof(fn{s}))")
        L("}")
        return "\n".join(out) + "\n"


MOD_S9 = """#mode=strict
~ module imported by the S9 fuzz programs
let const MSTEP: int = 3
let mstate: int = 0
define function mbump(n: int) -> int: {
   mstate += MSTEP
   return n + mstate
}
define function mfact(n: int) -> bigint: {
   let r: bigint = 1
   for i in 1..(n + 1) do: { r = r * i }
   return r
}
define class MBox: {
   #public:
      let self.v: int = 0
      define function __construct__(v: int) -> object: { self.v = v }
      define function get() -> int: { return self.v + MSTEP }
   #protected:
   #private:
}
"""


class GB:
    """Stage S9 programs: `bigint` parameters, results, variables and lists / dicts of them (values at the int64 edge), `x[a:b:c]` slices,
    `cached` functions and lambdas, imports of a strict module."""
    EDGES = [0, 1, -1, 2, 3, 7, 10, 2**31, 2**32, 2**53, 2**62, 2**62 + 1, 2**63 - 1, 2**63 - 2, -(2**63 - 1), 2**63, -(2**63), 2**64, 10**20, 10**30]
    STRS = ['"a"', '"bb"', '"zed"', '"x y"', '"kiwi"', '"apple"', '""']

    def __init__(self, rng):
        self.r = rng
        self.n = 0

    def lit(self):
        v = self.r.choice(self.EDGES) if self.r.random() < 0.75 else self.r.randint(-50, 50)
        if self.r.random() < 0.3:
            v = -v
        return f"({v})" if v < 0 else str(v)

    def small(self):
        v = self.r.choice([0, 1, -1, 2, 3, 5, 7, 63, 64, 70])
        return f"({v})" if v < 0 else str(v)

    def bexpr(self, d, names):
        r = self.r
        if d <= 0 or r.random() < 0.3:
            return r.choice(names) if names and r.random() < 0.7 else self.lit()
        a, b = self.bexpr(d - 1, names), self.bexpr(d - 1, names)
        k = r.choice(["+", "-", "*", "neg", "abs", "fdiv", "mod", "shl", "pow", "bsum", "bmul", "bint", "bid", "ternary", "band"])
        if k in ("+", "-", "*"): return f"({a} {k} {b})"
        if k == "neg": return f"(-{a})"
        if k == "abs": return f"abs({a})"
        if k == "fdiv": return f"({a} // {self.small() if r.random() < 0.8 else b})"
        if k == "mod": return f"({a} % {self.small() if r.random() < 0.8 else b})"
        if k == "shl": return f"({a} << {r.choice(['0', '1', '3', '31', '62', '63', '64'])})"
        if k == "pow": return f"({a} ** {r.choice(['0', '1', '2', '3'])})"
        if k == "bsum": return f"bsum({a}, {b})"
        if k == "bmul": return f"bmul({a}, {b})"
        if k == "bint": return f"bint({r.randint(-5, 9)})"
        if k == "bid": return f"bid({a})"
        if k == "band": return f"({a} && {b})"
        return f"({a} if {a} > {b} else {b})"

    def T(self, L, code):
        self.n += 1
        L(f"   try: {{ {code} }} catch Error as e{self.n} do: {{ println(\"E\", e{self.n}.message) }}")

    def program(self):
        r = self.r
        out = ["#mode=strict", "~ generated: stage S9", "import mbump, mfact, MBox, MSTEP from \"mod_s9_fz.ymm\"", "let calls: int = 0"]
        out += [
            "define function bint(i: int) -> bigint: { return i }",
            "define function bid(b: bigint) -> bigint: { return b }",
            "define function bsum(a: bigint, b: bigint) -> bigint: { return a + b }",
            "define function bmul(a: bigint, b: bigint) -> bigint: {",
            "   let r: bigint = a * b",
            "   return r",
            "}",
            "define function bpow2(b: bigint, k: int) -> bigint: {",
            "   let r: bigint = 1",
            "   for i in 0..k do: { r = r * b }",
            "   return r",
            "}",
            "define cached function cint(n: int) -> int: {\n   calls += 1\n   return n * 3\n}",
            "define cached function cbig(n: int) -> bigint: {\n   calls += 1\n   if n < 2: { return n }\n   return cbig(n - 1) + cbig(n - 2)\n}",
            "define cached function cflt(x: float, k: int) -> float: {\n   calls += 1\n   return x * k\n}",
            "define cached function cstr(s: str, n: int) -> str: {\n   calls += 1\n   return s * n\n}",
            "define cached function cnone(n: int) -> None: {\n   calls += 1\n   println(\"cnone\", n)\n}",
            "define cached function cbool(a: bool, b: int) -> bool: {\n   calls += 1\n   return a and b > 2\n}",
            "define function main() -> None: {",
        ]
        L = out.append
        T = lambda code: self.T(L, code)
        names = []
        for step in range(r.randint(6, 16)):
            k = r.choice(["bg", "bg", "bgp", "fn", "bl", "bd", "ca", "ca2", "sl", "sl", "mm", "imp", "idx", "cast"])
            s = str(step)
            if k == "bg":
                nm = f"b{s}"
                L(f"   let {nm}: bigint = {self.lit()}")
                names.append(nm)
                for _ in range(r.randint(2, 5)):
                    e = self.bexpr(3, names)
                    T(f"println({e}, {e} === {self.lit()}, {e} < {self.lit()})")
                T(f"{nm} = {self.bexpr(2, names)}")
                T(f"println({nm}, string({nm}), f\"{{{nm}}}\", {nm} === {self.lit()}, {nm} !== {nm})")
                if r.random() < 0.5:
                    T(f"{nm} += {self.bexpr(2, names)}")
                    T(f"println({nm})")
                if r.random() < 0.4:
                    L(f"   let inf{s} := {self.bexpr(3, names)}")
                    T(f"println(inf{s}, inf{s} === 0)")
            elif k == "bgp":
                a, b = self.bexpr(2, names), self.bexpr(2, names)
                T(f"println(bsum({a}, {b}), bmul({a}, {b}), bid({a}) === {self.small()}, bint({r.randint(-3, 3)}) === {r.randint(-3, 3)}, bint(2) === bint(2), bsum(1, 2) === 3, bpow2({a}, {r.randint(0, 4)}))")
            elif k == "fn":
                T(f"println(mfact({r.randint(0, 30)}), mfact({r.randint(0, 25)}) === mfact(5), bint(0) === 0)")
            elif k == "bl":
                nm = f"bl{s}"
                items = ", ".join(self.lit() for _ in range(r.randint(1, 5)))
                L(f"   let {nm}: list[bigint] = [{items}]")
                T(f"{nm}.append({self.bexpr(2, names)})")
                T(f"{nm}[0] = {self.bexpr(2, names)}")
                T(f"println({nm}, length({nm}), {nm}[0], {nm}[-1], {nm}[0] === {self.lit()}, {nm} === {nm}.copy(), {nm}.reversed())")
                L(f"   let acc{s}: bigint = 0")
                T(f"for x{s} in {nm} do: {{ acc{s} = acc{s} + x{s} * 3 }}")
                T(f"println(acc{s}, acc{s} > {self.lit()})")
                T(f"println({nm}[{r.randint(-2, 2)}], {nm}[int(bint({r.randint(0, 2)}))])")
                T(f"println({nm}.pop(), {nm})")
            elif k == "bd":
                nm = f"bd{s}"
                L(f"   let {nm}: dict[int, bigint] = {{}}")
                for _ in range(r.randint(1, 6)):
                    key = r.randint(-3, 8)
                    T(f"{nm}[{key}] = {self.bexpr(2, names)}")
                    if r.random() < 0.4:
                        T(f"{nm}[{key}] += {self.lit()}")
                T(f"println({nm}, length({nm}), {r.randint(-3, 8)} is in {nm}, {nm}[{r.randint(-3, 8)}])")
                T(f"println({nm}[{r.randint(-3, 8)}] === {self.lit()})")
            elif k == "ca":
                for _ in range(r.randint(2, 6)):
                    T(f"println(cint({r.randint(-3, 5)}), cbig({r.randint(0, 120)}), cflt({r.choice(['0.0', '(-0.0)', '1.5', '2.0'])}, {r.randint(0, 3)}), cstr({r.choice(self.STRS)}, {r.randint(0, 3)}), cbool({r.choice(['true', 'false'])}, {r.randint(1, 4)}), calls)")
                T(f"cnone({r.randint(0, 3)})")
                T(f"cnone({r.randint(0, 3)})")
                T("println(calls)")
            elif k == "ca2":
                L(f"   let la{s} := define cached lambda function(a: int) -> int: {{\n      calls += 1\n      return a * a + {r.randint(0, 9)}\n   }}")
                L(f"   let lb{s} := define cached lambda function(a: int, b: str) -> str: {{\n      calls += 1\n      return b * a\n   }}")
                for _ in range(r.randint(2, 5)):
                    T(f"println(la{s}({r.randint(-3, 4)}), lb{s}({r.randint(0, 3)}, {r.choice(self.STRS)}), calls)")
                T(f"println([1, 2, 1, 2].map(la{s}), calls)")
            elif k == "sl":
                base = r.choice(['"abcdefghij"', '"héllo wörld"', '""', '"x"'])
                items = ", ".join(str(r.randint(-9, 9)) for _ in range(r.randint(0, 9)))
                L(f"   let sx{s} := {base}")
                L(f"   let lx{s}: list[int] = [{items}]")
                def b():
                    return r.choice(["", self.small(), str(r.randint(-12, 12)), "length(sx%s)" % s, "int(bint(%d))" % r.randint(-2, 3)])
                for _ in range(r.randint(2, 5)):
                    a, e, st = b(), b(), r.choice(["", "", "1", "2", "-1", "-2", "3", "0", str(r.randint(-4, 4))])
                    spec = f"{a}:{e}" + (f":{st}" if st != "" or r.random() < 0.2 else "")
                    T(f"println(sx{s}[{spec}], lx{s}[{spec}], length(lx{s}[{spec}]))")
            elif k == "mm":
                n, m = r.randint(1, 3), r.randint(1, 3)
                rows = ", ".join("[" + ", ".join(self.lit() for _ in range(m)) + "]" for _ in range(n))
                nm = f"mm{s}"
                L(f"   let {nm}: list[list[bigint]] = [{rows}]")
                T(f"{nm}[0][0] = {self.bexpr(2, names)}")
                T(f"{nm}[0][{m - 1}] = {nm}[0][0] * {nm}[0][0]")
                T(f"println({nm}, {nm}.transpose(), {nm}[0][0] === {self.lit()}, length({nm}), length({nm}[0]))")
                L(f"   let cp{s} := ${nm}")
                T(f"cp{s}[0][0] = bint(1)")
                T(f"println(cp{s} === {nm}, cp{s}, {nm})")
                T(f"for row{s} in {nm} do: {{ for c{s} in row{s} do: {{ print(c{s}, \" \") }} }}")
                T("println()")
            elif k == "imp":
                T(f"println(mbump({r.randint(0, 9)}), mbump(1), MSTEP, MBox({r.randint(0, 5)}).get())")
            elif k == "idx":
                L(f"   let ix{s}: list[int] = [10, 20, 30]")
                T(f"println(ix{s}[int(bint({r.randint(0, 2)}))], int(bint({r.randint(0, 2)}) - bint(0)), int({self.bexpr(2, names)}))")
            elif k == "cast":
                T(f"println(bint({r.randint(-9, 9)}) + 0.5, bint({r.randint(1, 9)}) / 4, bint(7) // 2, float(bint(5)), bint(4) == 4, bint(3) == bint(0))")
                T(f"println({self.bexpr(2, names)} + 0.5, {self.bexpr(2, names)} / {r.choice(['3', '7', '2.5'])})")
        L("}")
        return "\n".join(out) + "\n"


class GS:
    """Stage S10 programs: variadic and keyword-collecting parameters (spread, omit, named), tuple +, set operators and inclusion,
    list ordering, `and` / `or` that yield an operand, classes with __to_bool__ / __lacks__ / __has__ and a one-object __destruct__."""
    INTS = [0, 1, -1, 2, 3, 5, 7, 10, 40, 100]
    FLOATS = ["0.0", "1.5", "-2.5", "2.0", "0.5", "10.25", "3.0"]
    STRS = ['"a"', '"bb"', '"zed"', '"x y"', '""', '"kiwi"', '"p"', '"q"']
    KEYS = ["alpha", "beta", "zeta", "k", "x", "y", "z", "mid", "w", "p", "q", "r", "aa", "bb"]

    def __init__(self, rng):
        self.r = rng
        self.n = 0

    def ints(self, lo, hi):
        return [self.r.choice(self.INTS) for _ in range(self.r.randint(lo, hi))]

    def T(self, L, code):
        self.n += 1
        L(f"   try: {{ {code} }} catch Error as e{self.n} do: {{ println(\"E\", e{self.n}.message) }}")

    def program(self):
        r = self.r
        out = ["#mode=strict", "~ generated: stage S10"]
        L = out.append
        use_class = r.random() < 0.6
        L("define function va(a: int, b: int = 5, *xs: int) -> int: {")
        L("   let t := a * 100 + b")
        L("   for x in xs do: { t += x }")
        L("   println(\"va\", a, b, length(xs))")
        L("   if length(xs) > 1: { t += xs[1] }")
        L("   return t")
        L("}")
        L("define function vf(*xs: float) -> float: {")
        L("   let t := 0.0")
        L("   for x in xs do: { t += x }")
        L("   return t")
        L("}")
        L("define function vs(sep: str, *xs: str) -> str: {")
        L("   let parts: list[str] = []")
        L("   for x in xs do: { parts.append(x) }")
        L("   return parts.join(sep)")
        L("}")
        L("define function vb(*xs: bool) -> int: {")
        L("   let n := 0")
        L("   for x in xs do: { if x: { n += 1 } }")
        L("   return n")
        L("}")
        L("define function kw(label: str, n: int = 1, **opts: int) -> int: {")
        L("   println(label, n, opts, length(opts))")
        L("   let t := n")
        L("   for k, v in opts do: { t += v }")
        L("   return t")
        L("}")
        L("define function kws(**o: str) -> None: {")
        L("   println(o)")
        L("   for k, v in o do: { print(k, v, \"\") }")
        L("   println()")
        L("}")
        L("define function both(a: int, *xs: int, **o: int) -> int: {")
        L("   println(a, length(xs), o)")
        L("   return a + length(o)")
        L("}")
        if use_class:
            L("define class Bx: {")
            L("   #public:")
            L("      let self.n: int = 0")
            L("      define function __construct__(n: int) -> object: { self.n = n }")
            L("      define function __to_bool__() -> bool: { println(\"tb\", self.n) return self.n > 0 }")
            L("      define function __has__(x: int) -> bool: { println(\"has\", x) return x === self.n }")
            L("      define function __lacks__(x: int) -> bool: { println(\"lacks\", x) return x > self.n }")
            L("   #protected:")
            L("   #private:")
            L("}")
            L("define class Sub: inherits Bx: {")
            L("   #public:")
            L("      define function __construct__(n: int) -> object: { super().__construct__(n) }")
            L("      define function __to_bool__() -> bool: { println(\"sub tb\", self.n) return self.n < 3 }")
            L("   #protected:")
            L("   #private:")
            L("}")
        L("define function main() -> None: {")
        L("   let sp: list[int] = [4, 5, 6]")
        L("   let spf: list[float] = [1.5, 2.5]")
        T = lambda c: self.T(L, c)
        for _ in range(r.randint(8, 16)):
            k = r.choice(["va", "vf", "vs", "vb", "kw", "kws", "both", "tup", "set", "setord", "lord", "andor", "andor2", "cls"] if use_class else
                         ["va", "vf", "vs", "vb", "kw", "kws", "both", "tup", "set", "setord", "lord", "andor", "andor2"])
            s = self.n + 1
            if k == "va":
                form = r.choice(["plain", "spread", "named", "omit", "defname"])
                a = r.choice(self.INTS)
                if form == "plain": T(f"println(va({a}{''.join(', ' + str(x) for x in self.ints(0, 4))}))")
                elif form == "spread": T(f"println(va({a}, {r.choice(self.INTS)}, *sp))")
                elif form == "named": T(f"println(va(b={r.choice(self.INTS)}, a={a}))")
                elif form == "omit": T(f"println(va({a}, omit{''.join(', ' + str(x) for x in self.ints(0, 3))}))")
                else: T(f"println(va({a}, b={r.choice(self.INTS)}))")
            elif k == "vf":
                form = r.choice(["plain", "spread", "mix"])
                if form == "plain": T(f"println(vf({', '.join(r.choice(self.FLOATS) for _ in range(r.randint(0, 4)))}))")
                elif form == "spread": T("println(vf(*spf))")
                else: T(f"println(vf({r.choice(self.INTS)}, {r.choice(self.FLOATS)}, {r.choice(self.INTS)}))")
            elif k == "vs":
                T(f"println(vs({r.choice(self.STRS)}{''.join(', ' + r.choice(self.STRS) for _ in range(r.randint(0, 4)))}))")
            elif k == "vb":
                T(f"println(vb({', '.join(r.choice(['true', 'false', '1 < 2', '3 < 2']) for _ in range(r.randint(0, 5)))}))")
            elif k == "kw":
                ks = r.sample(self.KEYS, r.randint(0, 4))
                args = [f"{kk}={r.choice(self.INTS)}" for kk in ks]
                if r.random() < 0.4: args.insert(r.randint(0, len(args)), f"n={r.choice(self.INTS)}")
                if r.random() < 0.3:
                    sk = r.sample(self.KEYS, r.randint(1, 3))
                    sk = [x for x in sk if x not in ks]
                    if sk:
                        args.insert(r.randint(0, len(args)), "**{" + ", ".join(f'"{x}": {r.choice(self.INTS)}' for x in sk) + "}")
                lab = r.choice(self.STRS)
                if r.random() < 0.3: args.insert(0, f"label={lab}")
                else: args.insert(0, lab)
                T(f"println(kw({', '.join(args)}))")
            elif k == "kws":
                ks = r.sample(self.KEYS, r.randint(0, 5))
                T(f"kws({', '.join(f'{kk}={r.choice(self.STRS)}' for kk in ks)})")
            elif k == "both":
                T(f"println(both({r.choice(self.INTS)}{''.join(', ' + str(x) for x in self.ints(0, 3))}{''.join(', ' + kk + '=' + str(r.choice(self.INTS)) for kk in r.sample(self.KEYS, r.randint(0, 3)))}))")
            elif k == "tup":
                def t():
                    items = []
                    for _ in range(r.randint(1, 3)):
                        items.append(r.choice([str(r.choice(self.INTS)), r.choice(self.FLOATS), r.choice(self.STRS), r.choice(["true", "false"])]))
                    return "(" + ", ".join(items) + ("," if len(items) == 1 else "") + ")"
                T(f"println({t()} + {t()}{(' + ' + t()) if r.random() < 0.4 else ''})")
            elif k == "set":
                def st():
                    if r.random() < 0.5:
                        return "{" + ", ".join(str(x) for x in sorted(set(self.ints(1, 5)))) + "}"
                    return "{" + ", ".join(sorted(set(r.choice(self.STRS) for _ in range(r.randint(1, 4))))) + "}"
                if r.random() < 0.5:
                    a = "{" + ", ".join(str(x) for x in sorted(set(self.ints(1, 6)))) + "}"
                    b = "{" + ", ".join(str(x) for x in sorted(set(self.ints(1, 6)))) + "}"
                else:
                    a = "{" + ", ".join(sorted(set(r.choice(self.STRS) for _ in range(r.randint(1, 5))))) + "}"
                    b = "{" + ", ".join(sorted(set(r.choice(self.STRS) for _ in range(r.randint(1, 5))))) + "}"
                ty = "set[int]" if a[1] != '"' else "set[str]"
                L(f"   let sa{s}: {ty} = {a}")
                L(f"   let sb{s}: {ty} = {b}")
                T(f"println(sa{s} - sb{s}, sb{s} - sa{s}, sa{s} + sb{s}, sa{s} || sb{s}, sa{s} && sb{s}, sa{s} ^^ sb{s})")
            elif k == "setord":
                a = "{" + ", ".join(str(x) for x in sorted(set(self.ints(1, 4)))) + "}"
                b = "{" + ", ".join(str(x) for x in sorted(set(self.ints(1, 4)))) + "}"
                L(f"   let oa{s}: set[int] = {a}")
                L(f"   let ob{s}: set[int] = {b}")
                T(f"println(oa{s} < ob{s}, oa{s} <= ob{s}, oa{s} > ob{s}, oa{s} >= ob{s}, oa{s} <= oa{s}, oa{s} < oa{s})")
            elif k == "lord":
                kind = r.choice(["int", "float", "bool"])
                def lst():
                    n = r.randint(0, 4)
                    if kind == "int": return "[" + ", ".join(str(r.choice([0, 1, 2, 3])) for _ in range(n)) + "]"
                    if kind == "float": return "[" + ", ".join(r.choice(["0.0", "1.5", "2.5", "1.0"]) for _ in range(n)) + "]"
                    return "[" + ", ".join(r.choice(["true", "false"]) for _ in range(n)) + "]"
                L(f"   let la{s}: list[{kind}] = {lst()}")
                L(f"   let lb{s}: list[{kind}] = {lst()}")
                T(f"println(la{s} < lb{s}, la{s} <= lb{s}, la{s} > lb{s}, la{s} >= lb{s})")
            elif k == "andor":
                vals = [(r.choice(self.INTS), "int"), (r.choice(self.FLOATS), "float")]
                (a, ta), (b, tb) = r.choice(vals), r.choice(vals)
                op = r.choice(["and", "or", "&", "|"])
                L(f"   let ax{s}: {ta} = {a}")
                L(f"   let bx{s}: {tb} = {b}")
                if ta == tb:
                    T(f"let rr{s} := ax{s} {op} bx{s}")
                    T(f"println(ax{s} {op} bx{s}, typeof(ax{s} {op} bx{s}))")
                else:
                    L(f"   let rr{s}: int | float = ax{s} {op} bx{s}")
                    T(f"println(rr{s}, typeof(rr{s}))")
            elif k == "andor2":
                op = r.choice(["and", "or"])
                a, b = r.choice(self.STRS), r.choice(self.STRS)
                L(f"   let sx{s}: str = {a}")
                L(f"   let sy{s}: str = {b}")
                T(f"println(sx{s} {op} sy{s}, (sx{s} {op} sy{s}) === sx{s}, sx{s} {op} sy{s} {op} \"fin\")")
            elif k == "cls":
                c1 = r.choice(["Bx", "Sub"])
                c2 = r.choice(["Bx", "Sub"])
                L(f"   let ca{s} := {c1}({r.choice([0, 1, 2, 5])})")
                L(f"   let cb{s} := {c2}({r.choice([0, 1, 2, 5])})")
                T(f"if ca{s}: {{ println(\"a yes\") }} else: {{ println(\"a no\") }}")
                if c1 == c2: T(f"println(!ca{s}, ca{s} and cb{s}, ca{s} or cb{s})")
                else: T(f"println(!ca{s}, !cb{s})")
                T(f"println({r.choice([0, 1, 2, 5])} is in ca{s}, {r.choice([0, 1, 2, 5])} is not in cb{s})")
                T(f"println(ca{s} == cb{s}, ca{s} if cb{s} else cb{s})")
        L("}")
        return "\n".join(out) + "\n"


class GU:
    """Stage S11 programs: unions of scalars (int | str, int | bool, int | float | str ...) as variables, parameters, results, fields and list
    elements; `and` / `or` yielding a union; ===, !==, typeof, string() on them; for-in over an object whose __traverse__ returns a list field."""
    UN = [("int | str", ["int", "str"]), ("int | bool", ["int", "bool"]), ("str | bool", ["str", "bool"]), ("int | float | str", ["int", "float", "str"]), ("float | str", ["float", "str"])]
    LITS = {"int": ["0", "1", "-1", "7", "42", "100"], "str": ['""', '"a"', '"bb"', '"zed"', '"7"'], "bool": ["true", "false"], "float": ["0.0", "1.5", "-2.5", "10.25"]}

    def __init__(self, rng):
        self.r = rng
        self.n = 0

    def lit(self, members):
        m = self.r.choice(members)
        return self.r.choice(self.LITS[m])

    def program(self):
        r = self.r
        out = ["#mode=strict", "~ generated: stage S11"]
        L = out.append
        ut, members = r.choice(self.UN)
        L(f"define function ident(x: {ut}) -> {ut}: {{ return x }}")
        L(f"define function pick(a: {ut}, b: {ut}, first: bool) -> {ut}: {{")
        L("   if first: { return a }")
        L("   return b")
        L("}")
        L(f"define function same(a: {ut}, b: {ut}) -> bool: {{ return a === b }}")
        L("define class Holder: {")
        L("   #public:")
        L(f"      let self.v: {ut} = {self.lit(members)}")
        L(f"      let self.items: list[{ut}] = []")
        L(f"      define function __construct__(v: {ut}) -> object: {{ self.v = v }}")
        L(f"      define function add(x: {ut}) -> Holder: {{ self.items.append(x) return self }}")
        L(f"      define function get() -> {ut}: {{ return self.v }}")
        L(f"      define function __traverse__() -> list[{ut}]: {{ return self.items }}")
        L("   #protected:")
        L("   #private:")
        L("}")
        L("define class Grid: {")
        L("   #public:")
        L("      let self.cells: list[int] = [0, 0, 0]")
        L("      define function __construct__() -> object: { }")
        L("      define function __at__(i: int) -> int: { return self.cells[i] }")
        L("      define function __put__(i: int, v: int) -> None: { println(\"put\", i, v) self.cells[i] = v }")
        L("   #protected:")
        L("   #private:")
        L("}")
        L("define function bump(d: dict[str, list[int]], k: str) -> None: { d[k].append(len_of(d, k)) }")
        L("define function len_of(d: dict[str, list[int]], k: str) -> int: { return length(d[k]) }")
        L("define function drain(q: list[str]) -> list[str]: {")
        L("   let out: list[str] = []")
        L("   while length(q) > 0 do: { out.append(q.pop(0)) }")
        L("   return out")
        L("}")
        L("define function main() -> None: {")
        L("   let dl: dict[str, list[int]] = {\"a\": [1, 2], \"b\": []}")
        L("   let ds: dict[str, list[str]] = {\"x\": [\"p\"], \"y\": []}")
        L("   let gr := Grid()")
        L(f"   let a: {ut} = {self.lit(members)}")
        L(f"   let b: {ut} = {self.lit(members)}")
        L(f"   let xs: list[{ut}] = [{', '.join(self.lit(members) for _ in range(r.randint(1, 4)))}]")
        L("   println(a, b, typeof(a), typeof(b), a === b, a !== b, string(a), xs, length(xs))")
        L("   if a: { println(\"a true\") } else: { println(\"a false\") }")
        for _ in range(r.randint(4, 9)):
            k = r.randint(0, 14)
            if k == 0:
                L(f"   a = {self.lit(members)}")
            elif k == 1:
                L(f"   b = ident({self.lit(members)})")
            elif k == 2:
                L(f"   xs.append({self.lit(members)})")
            elif k == 3:
                L("   println(pick(a, b, a === b), same(a, b), same(ident(a), b))")
            elif k == 4:
                L("   println(xs[0], typeof(xs[0]), xs[-1], xs.last(), xs.pop(), length(xs))")
                L(f"   xs.append({self.lit(members)})")
            elif k == 5:
                L(f"   let h{self.n} := Holder({self.lit(members)}).add({self.lit(members)}).add(a)")
                L(f"   println(h{self.n}.get(), h{self.n}.v, typeof(h{self.n}.v), h{self.n}.items)")
                L(f"   for e in h{self.n} do: {{ println(e, typeof(e), e === a) }}")
                self.n += 1
            elif k == 6:
                L(f"   let c{self.n}: {ut} = a and b")
                L(f"   let d{self.n}: {ut} = a or b")
                L(f"   println(c{self.n}, d{self.n}, typeof(c{self.n}), typeof(d{self.n}))")
                self.n += 1
            elif k == 7:
                L("   for e in xs do: { print(e, typeof(e), \" \") }")
                L("   println()")
            elif k == 8:
                L(f"   let t{self.n}: {ut} = ({self.lit(members)} if a === b else {self.lit(members)})")
                L(f"   println(t{self.n}, xs[0] === t{self.n})")
                self.n += 1
            elif k == 10:
                kk = r.choice(["a", "b", "c"])
                L(f"   try: {{ bump(dl, \"{kk}\") }} catch Error as ee{self.n} do: {{ println(ee{self.n}.message) }}")
                L(f"   dl[\"{r.choice(['a', 'b', 'n' + str(self.n)])}\"] = [{r.randint(0, 9)}, {r.randint(0, 9)}]")
                L("   println(dl, length(dl), dl[\"a\"] + [0])")
                self.n += 1
            elif k == 11:
                L(f"   ds[\"{r.choice(['x', 'y'])}\"].append(\"{r.choice(['u', 'v', 'w'])}\")")
                L("   for e in ds[\"x\"] do: { print(e, \" \") }")
                L("   println(ds, drain(ds[\"x\"]), ds)")
            elif k == 12:
                L(f"   try: {{ gr[{r.choice([0, 1, 2, 5])}] = {r.randint(0, 9)} }} catch Error as eg{self.n} do: {{ println(eg{self.n}.message, eg{self.n}.line) }}")
                L("   println(gr[0], gr[1], gr.cells)")
                self.n += 1
            elif k == 13:
                L("   let q: list[str] = [\"a\", \"b\", \"c\"]")
                L(f"   println(q.pop({r.choice([0, 1, -1])}), q)")
                L(f"   try: {{ q.pop({r.choice([0, 5, -7])}) println(q) }} catch Error as eq{self.n} do: {{ println(eq{self.n}.message) }}")
                self.n += 1
            else:
                L("   println(a == b, xs[0] == xs[-1], !a, bool(a))")
        L("   println(a, b, xs)")
        L("}")
        return "\n".join(out) + "\n"


class GM:
    """stage S12: set methods (union intersection difference symmetric_difference, the subset tests, to_list, is_empty, copy) on int and str sets"""
    def __init__(self, rng):
        self.r = rng

    def lit(self, t):
        r = self.r
        if t == "int":
            return "{" + ", ".join(str(r.choice([0, 1, 2, 3, 5, 7, 9, 10, 31, 32, 100, 255, 1000, -4, 2**40, 2**62])) for _ in range(r.randint(1, 7))) + "}"
        return "{" + ", ".join('"%s"' % r.choice(["a", "b", "c", "xy", "hello", "", "Z", "q1", "long string"]) for _ in range(r.randint(1, 6))) + "}"

    def program(self):
        r = self.r
        out = ["#mode=strict", "define function main() -> None: {"]
        names = []
        for i in range(r.randint(2, 4)):
            t = r.choice(["int", "str"])
            names.append((f"s{i}", t))
            out.append(f"   let s{i}: set[{t}] = {self.lit(t)}")
        for k in range(r.randint(4, 10)):
            a = r.choice(names)
            same = [n for n in names if n[1] == a[1]]
            b = r.choice(same)
            m = r.choice(["union", "intersection", "difference", "symmetric_difference", "issubset", "issuperset", "isdisjoint", "is_subset", "is_superset", "is_disjoint"])
            c = r.choice(["print", "chain", "list"])
            if m.startswith("is"):
                out.append(f"   println({a[0]}.{m}({b[0]}))")
            elif c == "print":
                out.append(f"   println({a[0]}.{m}({b[0]}))")
            elif c == "chain":
                d = r.choice(same)
                out.append(f"   println({a[0]}.{m}({b[0]}).{r.choice(['union', 'intersection', 'difference'])}({d[0]}).to_list())")
            else:
                out.append(f"   println({a[0]}.{m}({b[0]}).to_list(), {a[0]}.is_empty())")
            if r.random() < 0.3:
                out.append(f"   let c{k} := {a[0]}.copy()")
                out.append(f"   c{k}.add({'1' if a[1] == 'int' else chr(34) + 'k' + chr(34)})")
                out.append(f"   println(length(c{k}), length({a[0]}), c{k}.to_list(), c{k}, {a[0]}.copy())")
        out.append("}")
        return "\n".join(out) + "\n"


class GX:
    """stage S13: static fields (obj / Class reads and writes through a class chain), return / break / continue inside try with finally, `for a, b in xs, ys`,
    `x++` as a value, `is in` over a tuple"""
    def __init__(self, rng):
        self.r = rng

    def statics(self, out):
        r = self.r
        depth = r.randint(1, 3)
        names = []
        for k in range(r.randint(1, 3)):
            t = r.choice(["int", "int", "float", "str"])
            names.append((f"f{k}", t))
        classes = [f"K{i}" for i in range(depth)]
        lit = {"int": lambda: str(r.choice([0, 1, 5, 100, -3])), "float": lambda: r.choice(["0.5", "1.0", "2.25"]), "str": lambda: '"%s"' % r.choice(["a", "b", "xy"])}
        step = {"int": lambda: r.choice(["+= 1", "+= 10", "*= 2", "-= 3"]), "float": lambda: r.choice(["+= 0.5", "*= 2.0"]), "str": lambda: r.choice(['+= "!"', '+= "?"'])}
        for i, c in enumerate(classes):
            out.append(f"define class {c}: inherits {classes[i - 1]}: {{" if i else f"define class {c}: {{")
            out.append("   #public:")
            for n, t in names:
                if i == 0 or r.random() < 0.3:
                    out.append(f"      let obj.{n}: {t} = {lit[t]()}")
            out.append("      let self.id: int = 0" if i == 0 else "")
            if i == 0:
                out.append("      define function __construct__() -> object: {")
            else:
                out.append("      define function __construct__() -> object: {")
                out.append("         super().__construct__()")
            for n, t in names:
                if r.random() < 0.6:
                    out.append(f"         obj.{n} {step[t]()}")
            out.append("      }")
            for n, t in names:
                out.append(f"      define function get_{n}{i}() -> {t}: {{ return obj.{n} }}")
                out.append(f"      define function set_{n}{i}() -> None: {{ obj.{n} {step[t]()} }}")
            out.append("   #protected:")
            out.append("   #private:")
            out.append("}")
        out.append("define function main() -> None: {")
        objs = []
        for k in range(r.randint(3, 8)):
            a = r.randint(0, 5)
            c = r.choice(classes)
            op = r.random()
            if op < 0.4:
                out.append(f"   let o{k} := {c}()")
                objs.append((f"o{k}", c))
            elif op < 0.6 and objs:
                o, oc = r.choice(objs)
                n, t = r.choice(names)
                ci = classes.index(oc)
                out.append(f"   {o}.set_{n}{ci}()")
            elif op < 0.8:
                n, t = r.choice(names)
                cc = r.choice(classes)
                out.append(f"   {cc}.{n} {step[t]()}")
            if r.random() < 0.15:
                n, t = r.choice(names)
                cc = r.choice(classes)
                out.append(f"   {cc}.{n} = {lit[t]()}")
            if r.random() < 0.15:
                n, t = r.choice(names)
                cc = r.choice(classes)
                out.append(f"   let al{k} := {cc}.{n}")
                out.append(f"   al{k} {step[t]()}")
                out.append(f"   println(al{k}, {cc}.{n})")
            if objs and r.random() < 0.5:
                o, oc = r.choice(objs)
                n, t = r.choice(names)
                out.append(f"   println({o}.get_{n}{classes.index(oc)}(), {o}.{n})")
            out.append("   println(" + ", ".join(f"{cc}.{n}" for cc in classes for n, t in names[:2]) + ")")
        out.append("}")

    def tryfin(self, out):
        r = self.r
        out.append("define function work(n: int) -> int: {")
        out.append("   let acc: int = 0")
        out.append(f"   for i in range({r.randint(3, 6)}) do: {{")
        out.append("      acc += 1")
        def jump(ind, loop=True):
            ch = r.choice(["return acc + i", "break", "continue", "return -i"] if loop else ["return acc"])
            return ind + ch
        def inner(ind, d):
            lines = []
            lines.append(f"{ind}if i === {r.randint(0, 4)}: {{")
            lines.append(jump(ind + "   "))
            lines.append(f"{ind}}}")
            lines.append(f'{ind}println("body", i, acc)')
            if d > 0 and r.random() < 0.6:
                lines.append(f"{ind}try: {{")
                lines += inner(ind + "   ", d - 1)
                lines.append(f"{ind}}} finally do: {{")
                lines.append(f'{ind}   println("inner fin", i)')
                lines.append(f"{ind}   acc += 10")
                lines.append(f"{ind}}}")
            if r.random() < 0.3:
                lines.append(f"{ind}if n === {r.randint(0, 3)}: {{ throw ValueError, \"boom\" }}")
            return lines
        out.append("      try: {")
        out += inner("         ", 1)
        if r.random() < 0.5:
            out.append("      } catch ValueError as e do: {")
            out.append('         println("caught", e.message)')
            if r.random() < 0.5:
                out.append("         continue")
        out.append("      } finally do: {")
        out.append('         println("fin", i)')
        out.append("         acc += 100")
        out.append("      }")
        out.append("   }")
        out.append("   return acc")
        out.append("}")
        out.append("define function main() -> None: {")
        out.append("   for n in range(4) do: { println(work(n)) }")
        out.append("}")

    def multi(self, out):
        r = self.r
        out.append("define function main() -> None: {")
        for k in range(r.randint(2, 4)):
            ta = r.choice(["int", "float", "str", "bool"])
            tb = r.choice(["int", "float", "str", "bool"])
            def lst(t):
                lit = {"int": lambda: str(r.randint(-5, 50)), "float": lambda: r.choice(["0.5", "1.5", "2.0"]), "str": lambda: '"%s"' % r.choice(["a", "bb", "c"]), "bool": lambda: r.choice(["true", "false"])}[t]
                return "[" + ", ".join(lit() for _ in range(r.randint(0, 5))) + "]"
            out.append(f"   let a{k}: list[{ta}] = {lst(ta)}")
            out.append(f"   let b{k}: list[{tb}] = {lst(tb)}")
            out.append(f"   let n{k}: int = 0")
            out.append(f"   for x, y in a{k}, b{k} do: {{")
            out.append(f"      n{k} += 1")
            out.append(f"      println(x, y, n{k})")
            m = r.choice(["none", "app", "pop", "same"])
            if m == "app" and ta == "int":
                out.append(f"      if n{k} < 4: {{ a{k}.append(n{k}) }}")
            elif m == "pop":
                out.append(f"      if n{k} === 1 and length(b{k}) > 1: {{ b{k}.pop() }}")
            if r.random() < 0.3:
                out.append(f"      if n{k} === 3: {{ break }}")
            out.append("   }")
            out.append(f"   println(a{k}, b{k}, n{k})")
        out.append("   let s: list[int] = [1, 2, 3, 4]")
        out.append("   for p, q, w in s, s, [9, 8, 7] do: { println(p + q + w) }")
        out.append("}")

    def misc(self, out):
        r = self.r
        out.append("define function main() -> None: {")
        out.append(f"   let xs: list[int] = [{', '.join(str(r.randint(-3, 9)) for _ in range(5))}]")
        out.append("   let i: int = 0")
        for k in range(r.randint(4, 9)):
            c = r.random()
            ix = r.randint(0, 4)
            if c < 0.3:
                out.append(f"   let v{k}: int = {r.choice(['xs[%d]++' % ix, '++xs[%d]' % ix, 'xs[%d]--' % ix, '--xs[%d]' % ix])}")
                out.append(f"   println(v{k}, xs)")
            elif c < 0.5:
                out.append(f"   let w{k}: int = {r.choice(['i++', '++i', 'i--', '--i'])}")
                out.append(f"   println(w{k}, i)")
            elif c < 0.8:
                items = ", ".join(str(r.randint(0, 6)) for _ in range(r.randint(2, 4)))
                out.append(f"   println({r.randint(0, 6)} is {r.choice(['in', 'not in'])} ({items}), \"b\" is in (\"a\", \"b\"), {r.choice(['1.0', '2'])} is in (1, 2.0))")
            else:
                out.append(f"   println(xs[{ix}] is in ({r.randint(0, 5)}, {r.randint(0, 5)}))")
        out.append("}")

    def destruct(self, out):
        """one class with __destruct__, ONE construction (a `let` in some block of some function), calls, loops, caught and uncaught errors"""
        r = self.r
        out += ["define class R: {", "   #public:", "      define function __construct__(n: int) -> object: {", "         let self.n: int = n", '         println("open", n)', "      }",
                '      define function __destruct__() -> None: { println("close", self.n) }', "      define function get() -> int: { return self.n }", "   #private:", "   #protected:", "}"]
        out.append("define function leaf(n: int) -> int: {")
        out.append(f"   if n === {r.randint(0, 4)}: {{ throw ValueError, \"leaf\" }}")
        out.append("   return n + 1")
        out.append("}")
        out.append("define function mk(n: int) -> int: {")
        out.append("   let t: int = 0")
        out.append(f"   for i in range({r.randint(1, 4)}) do: {{")
        out.append("      t += leaf(i + n)")
        pos = r.choice(["loop", "func", "if"])
        if pos == "loop":
            out.append("      let o := R(i + n)")
            out.append(f"      if i === {r.randint(0, 3)}: {{ {r.choice(['continue', 'break'])} }}")
            out.append("      t += o.get()")
        out.append("   }")
        if pos == "func":
            out.append("   let o := R(n)")
            out.append(f"   if n === {r.randint(0, 3)}: {{ return o.get() + t }}")
            out.append("   t += leaf(n)")
            out.append("   t += o.get()")
        if pos == "if":
            out.append("   if t > 0: {")
            out.append("      let o := R(t)")
            out.append("      t += leaf(t % 5)")
            out.append(f"      if t === {r.randint(0, 6)}: {{ return o.get() }}")
            out.append("   }")
        out.append("   return t")
        out.append("}")
        out.append("define function main() -> None: {")
        out.append("   for n in range(4) do: {")
        out.append("      try: {")
        out.append("         println(mk(n))")
        out.append("      } catch ValueError as e do: {")
        out.append('         println("caught", e.message)')
        out.append("      }")
        out.append("   }")
        if r.random() < 0.4:
            out.append("   println(mk(0))")
        out.append("}")

    def program(self):
        out = ["#mode=strict"]
        r = self.r
        kind = r.choice(["static", "static", "try", "try", "multi", "misc", "destruct", "destruct"])
        getattr(self, {"static": "statics", "try": "tryfin", "multi": "multi", "misc": "misc", "destruct": "destruct"}[kind])(out)
        return "\n".join(l for l in out if l != "") + "\n"


class GY:
    """stage S15: the general shapes behind the native_diffs of S14: reference loop variables over dicts and lists, `throw` of Warnings / non-Error
    classes, const and plain arguments to `@` parameters, `$` of aliased and nested elements, self-referencing initialisers, argument evaluation order,
    errors without a message, __display__ that prints self, errors inside __destruct__"""
    def __init__(self, rng):
        self.r = rng

    def dictref(self, out):
        r = self.r
        keys = r.sample(["a", "b", "c", "d"], r.randint(1, 3))
        vals = [r.choice([r.randint(-5, 9), r.randint(-5, 9), 2**63 - 1, -2**63 + 1, 2**62]) for _ in keys]
        body = r.choice(["v = v * 10", "v += 1", "v = 0 - v"])
        out.append("define function main() -> None: {")
        if r.random() < 0.25:
            out.append("   let d: dict[str, int] = {" + ", ".join(f'"{k}": {v}' for k, v in zip(keys, vals)) + "}")
            out.append(f"   for k, @v in d do: {{ {body} }}")
            out.append("   println(d)")
        out.append("   let l: list[int] = [" + ", ".join(str(v) for v in vals) + "]")
        out.append(f"   try: {{ for @x in l do: {{ {body.replace('v', 'x')} }} }} catch Error as er do: {{ println(er.message) }}")
        out.append("   println(l)")
        out.append("   let t: list[str] = [\"p\", \"q\"]")
        out.append("   for @s in t do: { s += \"!\" }")
        out.append("   println(t)")
        out.append("}")

    def warn(self, out):
        r = self.r
        out.append("define class Mine: inherits Warning: { #public: #protected: #private: }")
        out.append("define class MyErr: inherits ValueError: { #public: #protected: #private: }")
        out.append("define function f(n: int) -> int: {")
        for k in range(r.randint(1, 3)):
            t = r.choice(["Warning", "Mine", "DeprecationWarning", "MyErr", "ValueError"])
            c = r.choice(["Warning", "Error", "Mine", "ValueError", "RuntimeError", "MyErr", "DeprecationWarning"])
            out.append(f"   try: {{ throw {t}, \"m{k}\"")
            out.append(f"      println(\"after {k}\") }} catch {c} as e{k} do: {{ println(\"caught\", e{k}.message) }}")
        if r.random() < 0.5:
            t = r.choice(["Warning", "Mine", "ValueError"])
            out.append(f"   throw {t}, \"top\"")
            out.append("   println(\"after top\")")
        out.append("   return n")
        out.append("}")
        out.append("define function main() -> None: {")
        out.append("   try: { println(f(1)) } catch Error as e do: { println(\"outer\", e) }")
        out.append("}")

    def refargs(self, out):
        r = self.r
        out.append("define class K: {")
        out.append("   #public:")
        out.append("      define function addi(@v: int) -> None: { v += 1 }")
        out.append("      define function adds(@v: str) -> None: { v += \"x\" }")
        out.append("      define function addl(@v: list[int]) -> None: { v.append(1) }")
        out.append("      define function setl(@v: list[int]) -> None: { v = [7, 7] }")
        out.append("   #private:")
        out.append("   #protected:")
        out.append("}")
        out.append("define function bump(@n: int) -> None: { n += 1 }")
        out.append("define function bumpl(@v: list[int]) -> None: { v = v + [9] }")
        out.append("define function main() -> None: {")
        out.append("   let k: K = K()")
        kind = r.choice(["const", "plain"])
        out.append("   let %s a: int = 2" % ("const" if kind == "const" else ""))
        out.append("   let s: str = \"s\"")
        out.append("   let l: list[int] = [1]")
        out.append("   let l2: list[int] = [5]")
        calls = [("   k.addi(%s)", "a"), ("   k.adds(%s)", "s"), ("   k.addl(%s)", "l"), ("   k.setl(%s)", "l2"), ("   bump(%s)", "a"), ("   bumpl(%s)", "l")]
        for _ in range(r.randint(1, 4)):
            c, v = r.choice(calls)
            if kind == "const" and v == "a":
                out.append("   try: {" + (c % ("@" + v)).strip() + "} catch Error as e do: { println(e.message) }")
            elif r.random() < 0.5:
                out.append(c % ("@" + v))
            else:
                out.append(c % v)
        out.append("   println(a, s, l, l2)")
        out.append("}")

    def copies(self, out):
        r = self.r
        out.append("define function main() -> None: {")
        out.append("   let x: list[int] = [1]")
        out.append("   let z: list[int] = [2, 3]")
        out.append("   let y: list[list[int]] = [x, " + r.choice(["x", "z", "x"]) + "]")
        out.append("   let w: list[list[int]] = $y")
        out.append("   w[0].append(%d)" % r.randint(4, 9))
        if r.random() < 0.5:
            out.append("   w[1].append(%d)" % r.randint(4, 9))
        out.append("   println(x, z, y, w)")
        out.append("   let a: list[int] = [1]")
        out.append("   let c: list[list[list[int]]] = [[a]]")
        out.append("   let e: list[list[list[int]]] = $c")
        out.append("   e[0][0].append(7)")
        out.append("   println(a, c, e)")
        out.append("   let const q: list[list[int]] = [[1]]")
        out.append("   let d: list[list[int]] = " + r.choice(["q", "$q"]))
        out.append("   try: { d[0].append(2) } catch Error as er do: { println(er.message) }")
        out.append("   println(q, d)")
        out.append("}")

    def shadow(self, out):
        r = self.r
        out.append("define function f(factor: int) -> list[int]: {")
        out.append("   let r: list[int] = []")
        out.append("   for v in [1, 2, 3] do: {")
        out.append(f"      let factor: int = factor * {r.randint(2, 4)} + {r.randint(0, 2)}")
        out.append("      if v === 2: {")
        out.append("         let factor: int = factor - 1")
        out.append("         r.append(factor)")
        out.append("      }")
        out.append("      r.append(v * factor)")
        out.append("   }")
        out.append("   return r")
        out.append("}")
        out.append("define function main() -> None: {")
        out.append("   println(f(%d))" % r.randint(1, 5))
        out.append("}")

    def order(self, out):
        r = self.r
        out.append("define class C: {")
        out.append("   #public:")
        out.append("      define function __construct__() -> object: { let self.n: int = 0")
        out.append("let self.s: str = \"\" }")
        out.append("      define function tick() -> C: { self.n += 1  self.s += \"t\"  return self }")
        out.append("      define function val() -> int: { self.n += 10  return self.n }")
        out.append("   #protected:")
        out.append("   #private:")
        out.append("}")
        out.append("define function pair(a: int, b: int) -> int: { return a * 100 + b }")
        out.append("define function main() -> None: {")
        out.append("   let c: C = C()")
        shapes = ["   println(c.tick().n, c.tick().n)", "   println(c.val(), c.val(), c.n)", "   println(pair(c.val(), c.val()))", "   println(c.tick().s, c.tick().s)",
                  "   println(c.val() + c.val() * 2)", "   println(c.n, c.val(), c.n)"]
        for _ in range(r.randint(2, 4)):
            out.append(r.choice(shapes))
        out.append("}")

    def errtext(self, out):
        r = self.r
        out.append("define class E1: inherits ValueError: { #public: #protected: #private: }")
        out.append("define class E2: inherits E1: {")
        out.append("   #public:")
        out.append("   #protected:")
        out.append("   #private:")
        out.append("}")
        out.append("define class Loop: {")
        out.append("   #public:")
        out.append("      define function __display__() -> str: { return f\"Loop {self}\" }")
        out.append("   #private:")
        out.append("   #protected:")
        out.append("}")
        out.append("define class Res: {")
        out.append("   #public:")
        out.append("      define function __construct__() -> object: { let self.n: int = 0 }")
        out.append("      define function __destruct__() -> None: { println(%s) }" % r.choice(["1 / self.n", "\"bye\"", "10 % self.n"]))
        out.append("   #private:")
        out.append("   #protected:")
        out.append("}")
        out.append("define function main() -> None: {")
        out.append("   try: { throw E1() } catch E1 as e do: { println(e) }")
        out.append("   try: { throw E1, \"%s\" } catch Error as e do: { println(e) }" % r.choice(["", "x"]))
        out.append("   try: { throw E2, \"%s\" } catch E1 as e do: { println(e, e.message) }" % r.choice(["", "y"]))
        out.append("   try: { println(Loop()) } catch Error as e do: { println(e) }")
        if r.random() < 0.7:
            out.append("   let _r: Res = Res()")
        out.append("   println(\"done\")")
        out.append("}")

    def program(self):
        out = ["#mode=strict"]
        kind = self.r.choice(["dictref", "warn", "refargs", "refargs", "copies", "copies", "shadow", "order", "order", "errtext"])
        getattr(self, kind)(out)
        return "\n".join(l for l in out if l != "") + "\n"


class GZ:
    """stage S16: `let r = @x` aliases of locals, `@l[i]` element references, `return @local`, swap(@a, @b), list(range(..)), main(args: list[..]), and a
    `throw Warning` met at run time by the try blocks of the callers"""
    def __init__(self, rng):
        self.r = rng

    def alias(self, out):
        r = self.r
        vals = [r.choice([r.randint(-9, 9), 2**62, -2**62, 7]) for _ in range(3)]
        out.append("define function main() -> None: {")
        out.append(f"   let x: int = {vals[0]}")
        out.append("   let r: int = @x")
        for _ in range(r.randint(2, 5)):
            out.append("   " + r.choice(["r += 3", "r = r * 2", "r++", "r = 0 - r", "r -= 1", "x += 2", "x = x + r"]))
        out.append("   println(x, r)")
        if r.random() < 0.5:
            out.append("   let q := @r")
            out.append("   q = q + 1")
            out.append("   println(x, r, q)")
        out.append(f"   let l: list[int] = [{vals[1]}, {vals[2]}, 5]")
        out.append(f"   let e: int = @l[{r.choice([0, 1, 2, -1])}]")
        out.append("   " + r.choice(["e = e * 3", "e += 1", "e = 0 - e", "e++"]))
        out.append("   println(l, e, length(l))")
        if r.random() < 0.5:
            out.append("   let s: str = \"ab\"")
            out.append("   let rs: str = @s")
            out.append("   " + r.choice(["rs += \"c\"", "rs.upper()", "rs = rs + rs"]))
            out.append("   println(s, rs)")
        out.append("   let fl: list[float] = [1.5, 2.5]")
        out.append("   let fe: float = @fl[1]")
        out.append("   fe = fe * 2.0")
        out.append("   println(fl)")
        out.append(f"   try: {{ let z := @l[{r.choice([3, 9, -7])}]  println(z) }} catch IndexError as er do: {{ println(er.message) }}")
        out.append("}")

    def retref(self, out):
        r = self.r
        out.append("define function mk(n: int) -> int: {")
        out.append("   let t: int = n * 2")
        out.append("   if n > %d: { return @t }" % r.randint(0, 4))
        out.append("   return t")
        out.append("}")
        out.append("define function pass(v: int) -> int: { return @v }")
        out.append("define function main() -> None: {")
        for _ in range(3):
            out.append(f"   try: {{ println(mk({r.randint(0, 8)})) }} catch OwnershipError as e do: {{ println(\"own\", e.message) }}")
        out.append("   try: { println(pass(2)) } catch RuntimeError as e do: { println(\"rt\", e.message) }")
        out.append("}")

    def swaps(self, out):
        r = self.r
        out.append("define function main() -> None: {")
        out.append(f"   let a: int = {r.randint(-9, 9)}")
        out.append(f"   let b: int = {r.randint(-9, 9)}")
        out.append("   swap(@a, @b)")
        out.append("   println(a, b)")
        out.append(f"   let l: list[int] = [{', '.join(str(r.randint(0, 9)) for _ in range(4))}]")
        out.append(f"   try: {{ swap(@l[{r.randint(-1, 3)}], @l[{r.randint(0, 5)}]) }} catch IndexError as e do: {{ println(e.message) }}")
        out.append("   println(l)")
        out.append("   let s: str = \"p\"")
        out.append("   let t: str = \"qq\"")
        out.append("   swap(@s, @t)")
        out.append("   println(s, t)")
        out.append("}")

    def ranges(self, out):
        r = self.r
        out.append("define function main(args: list[str]) -> None: {")
        out.append("   println(length(args))")
        for _ in range(3):
            a = [r.randint(-3, 6) for _ in range(r.randint(1, 3))]
            out.append(f"   try: {{ println(list(range({', '.join(map(str, a))}))) }} catch ValueError as e do: {{ println(e.message) }}")
        out.append("}")

    def warns(self, out):
        r = self.r
        out.append("define function w(n: int) -> int: {")
        out.append(f"   throw {r.choice(['Warning', 'DeprecationWarning'])}, \"w\" + string(n)")
        out.append("   return n + 1")
        out.append("}")
        out.append("define function mid(n: int) -> int: {")
        out.append("   let k: int = w(n)")
        out.append("   println(\"mid\", k)")
        out.append("   return k")
        out.append("}")
        out.append("define function main() -> None: {")
        for i in range(r.randint(2, 4)):
            c = r.choice(["Warning", "Error", "ValueError", "DeprecationWarning", "RuntimeError"])
            if r.random() < 0.5:
                out.append(f"   try: {{ println(mid({i})) }} catch {c} as e{i} do: {{ println(\"c\", e{i}.message) }}")
            else:
                out.append(f"   println(mid({i}))")
        out.append("}")

    def program(self):
        out = ["#mode=strict"]
        kind = self.r.choice(["alias", "alias", "retref", "swaps", "ranges", "warns", "warns"])
        getattr(self, kind)(out)
        return "\n".join(l for l in out if l != "") + "\n"


class GV:
    """stage S17: unions as std::variant: None inside a union, widening (`int | str` into `int | str | None`), narrowing after `=== None`, lists and
    dicts of unions (`dict[str, int | float]`), unions written in either order, literals whose union element type is inferred"""
    UN = [["int", "str"], ["int", "bool"], ["str", "bool"], ["int", "float", "str"], ["float", "str"], ["int", "float", "bool"]]
    LITS = {"int": ["0", "1", "-1", "7", "42", "100"], "str": ['""', '"a"', '"bb"', '"zed"', '"7"'], "bool": ["true", "false"], "float": ["0.0", "1.5", "-2.5", "10.25"]}

    def __init__(self, rng):
        self.r = rng
        self.n = 0

    def lit(self, members):
        return self.r.choice(self.LITS[self.r.choice(members)])

    def tname(self, members, none=False):
        m = list(members)
        self.r.shuffle(m)
        if "int" in m and "float" in m and m.index("float") < m.index("int") and self.r.random() < 0.85:
            m.remove("int")
            m.insert(m.index("float"), "int")  # `float` before `int` is a union the native backend refuses (the VM stores an int there as a float): a few of them stay
        if none:
            m.insert(self.r.randint(0, len(m)), "None")
        return " | ".join(m)

    def program(self):
        r = self.r
        out = ["#mode=strict", "~ generated: stage S17"]
        L = out.append
        members = r.choice(self.UN)
        T = self.tname(members)
        W = self.tname(members, True)
        D = r.choice([["int", "float"], ["int", "str"], ["int", "float", "str"], ["float", "bool"]])
        DT = self.tname(D)
        L(f"define function ident(x: {T}) -> {T}: {{ return x }}")
        L(f"define function widen(x: {T}) -> {W}: {{ return x }}")
        L(f"define function maybe(x: {T}, keep: bool) -> {W}: {{")
        L("   if keep: { return x }")
        L("   return None")
        L("}")
        L(f"define function descr(x: {W}) -> str: {{")
        L("   if x === None: { return \"none\" }")
        L(f"   let y: {T} = x")
        L("   return \"v=\" + string(y)")
        L("}")
        L("define function main() -> None: {")
        L(f"   let a: {T} = {self.lit(members)}")
        L(f"   let b: {W} = {self.lit(members)}")
        L(f"   let xs: list[{W}] = [{', '.join(self.lit(members) if r.random() < 0.7 else 'None' for _ in range(r.randint(1, 4)))}]")
        L(f"   let d: dict[str, {DT}] = {{\"p\": {self.lit(D)}, \"q\": {self.lit(D)}}}")
        L("   println(a, b, xs, length(xs), d[\"p\"], typeof(a), typeof(b))")
        for _ in range(r.randint(4, 10)):
            k = r.randint(0, 13)
            if k == 0:
                L(f"   a = {self.lit(members)}")
            elif k == 1:
                L(f"   b = widen(a)")
            elif k == 2:
                L(f"   b = None")
            elif k == 3:
                L(f"   xs.append(maybe(a, {r.choice(['true', 'false'])}))")
            elif k == 4:
                L("   println(descr(b), descr(None), descr(widen(a)), descr(xs[0]))")
            elif k == 5:
                L("   if b === None: { println(\"b none\") } else: {")
                L(f"      let c: {T} = b")
                L("      println(\"b is\", c, typeof(c), c === a)")
                L("   }")
            elif k == 6:
                L(f"   d[\"{r.choice(['p', 'q', 'r', 's'])}\"] = {self.lit(D)}")
                L("   println(length(d), d[\"p\"], typeof(d[\"p\"]))")
            elif k == 7:
                L("   for k, v in d do: { println(k, v, typeof(v)) }")
            elif k == 8:
                L("   println(a === b, a !== b, b === None, b !== None, xs[0] === b, a == b, !a, bool(a))")
            elif k == 9:
                L(f"   println(d, length(d), d[\"{r.choice(['p', 'q'])}\"] === {self.lit(D)})")
            elif k == 10:
                L(f"   let m{self.n}: list[{W}] = [a, b, None]")
                L(f"   println(m{self.n}, length(m{self.n}), m{self.n}[1] === None)")
                self.n += 1
            elif k == 11:
                L(f"   let i{self.n} := [{self.lit(members)}, {self.lit(members)}, {self.lit(members)}]")
                L(f"   println(i{self.n}, length(i{self.n}), i{self.n}[0], typeof(i{self.n}[1]))")
                self.n += 1
            elif k == 12:
                L(f"   let j{self.n} := {{\"u\": {self.lit(D)}, \"v\": {self.lit(D)}}}")
                L(f"   println(j{self.n}, j{self.n}[\"u\"], typeof(j{self.n}[\"v\"]))")
                self.n += 1
            else:
                L(f"   let e{self.n}: {W} = a if a === b else None")
                L(f"   println(e{self.n}, e{self.n} === None)")
                self.n += 1
        L("   println(a, b, xs, d)")
        L("}")
        return "\n".join(out) + "\n"


class GW:
    """stage S18: narrowing: `is T`, `is not T`, `typeof(x) === "..."`, `x !== None`, the `as` bindings (copy, const, @ reference, @const reference) in if / elif / while,
    plain narrowing of stable locals, unions of classes narrowed with `is Class as c`"""
    UN = [["int", "str"], ["int", "bool"], ["str", "bool"], ["int", "float", "str"], ["float", "str"], ["int", "float", "bool"], ["int", "str", "bool"]]
    LITS = {"int": ["0", "1", "-1", "7", "42", "100"], "str": ['""', '"a"', '"bb"', '"zed"', '"7"'], "bool": ["true", "false"], "float": ["0.0", "1.5", "-2.5", "10.25"]}
    TNAME = {"int": "int", "str": "str", "bool": "bool", "float": "float", "None": "None"}
    TYPEOF = {"int": "integer", "str": "string", "bool": "boolean", "float": "float", "None": "None"}
    # a write through a reference that keeps the alternative
    REFWRITE = {"int": "{r} = 7", "str": "{r} = {r} + \"x\"", "bool": "{r} = false", "float": "{r} = 2.5"}

    def __init__(self, rng):
        self.r = rng
        self.n = 0

    def lit(self, members):
        return self.r.choice(self.LITS[self.r.choice(members)])

    def tname(self, members, none=False):
        m = list(members)
        self.r.shuffle(m)
        if "int" in m and "float" in m and m.index("float") < m.index("int"):
            m.remove("int")
            m.insert(m.index("float"), "int")
        if none:
            m.insert(self.r.randint(0, len(m)), "None")
        return " | ".join(m)

    def test(self, v, t, members_none):
        """a test of type t on v, returned as (condition text, narrowing target)"""
        r = self.r
        form = r.randint(0, 3)
        if t == "None":
            return (f"{v} is None" if form < 2 else f"{v} === None" if form == 2 else f"typeof({v}) === \"None\""), None
        if form == 0:
            return f"{v} is {self.TNAME[t]}", t
        if form == 1:
            return f"typeof({v}) === \"{self.TYPEOF[t]}\"", t
        if form == 2 and t == "str":
            return f"{v} is string", t
        return f"{v} is {self.TNAME[t]}", t

    def body_use(self, name, t, how):
        """statements that use a narrowed binding"""
        if t == "int":
            return f"acc += {name}" if how in ("copy", "const") else f"acc += {name}"
        if t == "str":
            return f"acc += length({name})"
        if t == "bool":
            return f"acc += 1 if {name} else 2"
        return f"acc += 3 if {name} > 1.0 else 4"

    def func(self, i, members, none):
        r = self.r
        T = self.tname(members, none)
        L = []
        L.append(f"define function f{i}(x: {T}) -> str: {{")
        L.append("   let acc := 0")
        L.append("   let out := \"\"")
        alts = list(members) + (["None"] if none else [])
        r.shuffle(alts)
        first = True
        for t in alts[: r.randint(1, len(alts))]:
            cond, tgt = self.test("x", t, none)
            kw = "if" if first else "elif"
            first = False
            how = r.choice(["plain", "copy", "const", "ref", "refconst"]) if tgt else "plain"
            def blk(head, stmts):
                L.append(f"   {head}: {{")
                for st in stmts:
                    L.append(f"      {st}")
                L.append("   }")
            if tgt is None:
                blk(f"{kw} {cond}", ["out += \"none;\""])
                continue
            nm = f"n{self.n}"
            self.n += 1
            if how == "plain":
                blk(f"{kw} {cond}", [f"out += \"{t};\""])
            elif how == "copy":
                blk(f"{kw} {cond} as {nm}", [self.body_use(nm, t, how), f"out += \"{t}c;\""])
            elif how == "const":
                blk(f"{kw} {cond} as const {nm}", [self.body_use(nm, t, how), f"out += \"{t}k;\""])
            elif how == "ref":
                blk(f"{kw} {cond} as @{nm}", [self.REFWRITE[t].format(r=nm), self.body_use(nm, t, how), f"out += \"{t}r;\""])
            else:
                blk(f"{kw} {cond} as @const {nm}", [self.body_use(nm, t, how), f"out += \"{t}q;\""])
        if r.random() < 0.6:
            L.append("   else: {\n      out += \"other;\"\n   }")
        L.append("   return out + string(acc) + \"|\" + string(x)")
        L.append("}")
        return T, L

    def program(self):
        r = self.r
        out = ["#mode=strict", "~ generated: stage S18"]
        L = out.append
        fs = []
        for i in range(r.randint(2, 4)):
            members = r.choice(self.UN)
            none = r.random() < 0.5
            T, lines = self.func(i, members, none)
            for ln in lines:
                L(ln)
            fs.append((i, members, none, T))
        # a class union
        cu = r.random() < 0.6
        if cu:
            L("define class A: {\n   #public:\n      let self.v: int = 0\n      define function __construct__(v: int) -> object: { self.v = v }\n   #protected:\n   #private:\n}")
            L("define class B: {\n   #public:\n      let self.w: str = \"\"\n      define function __construct__(w: str) -> object: { self.w = w }\n   #protected:\n   #private:\n}")
            L("define function g(x: A | B | None) -> str: {")
            L("   if x is A as a: {\n      a.v += 1\n      return \"A\" + string(a.v)\n   }")
            L("   elif x is B as @b: {\n      b.w += \"!\"\n      return \"B\" + b.w\n   }")
            L("   return \"none\"")
            L("}")
            L("define function h(x: A | B) -> int: {")
            L("   if x is A: { return 1 }")
            L("   return 2")
            L("}")
        L("define function main() -> None: {")
        for (i, members, none, T) in fs:
            vals = [self.lit(members) for _ in range(3)] + (["None"] if none else [])
            for j, v in enumerate(vals):
                L(f"   let v{i}_{j}: {T} = {v}")
                L(f"   println(f{i}(v{i}_{j}), v{i}_{j})")
        # plain narrowing of a stable local, while with as
        members = r.choice(self.UN)
        T = self.tname(members, True)
        L(f"   let w: {T} = {self.lit(members)}")
        L("   let steps := 0")
        pick = r.choice([m for m in members])
        L(f"   while {self.test('w', pick, True)[0]} as k do: {{")
        L("      steps += 1")
        L("      if steps >= 2: {\n         w = None\n      } else: {\n         w = k\n      }")
        L("   }")
        L("   println(steps, w)")
        pick2 = r.choice(members)
        c2 = self.test("w", pick2, True)[0]
        L(f"   if {c2}: {{ println(\"again\", w) }}")
        L(f"   if not ({c2}): {{ println(\"not\", w) }}")
        if cu:
            L("   let a: A | B | None = A(3)")
            L("   let b: A | B | None = B(\"q\")")
            L("   let c: A | B | None = None")
            L("   println(g(a), g(b), g(c), g(a))")
            L("   let d: A | B = B(\"z\")")
            L("   println(h(d), h(A(1)))")
            L("   if a is A as @ra: {\n      ra.v = 40\n   }")
            L("   println(g(a))")
            L("   if b is not None as keep: {\n      println(g(keep))\n   }")
        L("}")
        return "\n".join(out) + "\n"


class GA:
    """stage S19: the library rows added in S19 that the native backend takes through the boxed call: Os (files in a private folder, Env, SetEnv, Cwd),
    Time.Format / Time.Local on fixed timestamps, Math.Arcsinh / Arccosh / RoundToPower (an `int | float` result), with typed stores and printing"""
    def __init__(self, rng):
        self.r = rng
        self.n = 0

    def nm(self):
        self.n += 1
        return str(self.n)

    def program(self):
        r = self.r
        out = ["#mode=strict", "~ generated: stage S19", "import Os", "import Time", "import Math", "define function main() -> None: {"]
        L = out.append
        d = f"s19_dir_{r.randint(0, 99999)}"
        L(f"   let const d: str = \"{d}\"")
        L("   Os.MkDir(d)")
        names = ["a.txt", "b.txt", "c.txt"]
        r.shuffle(names)
        for nme in names[: r.randint(1, 3)]:
            L(f"   Os.Make(d, \"{nme}\")")
            L(f"   println(Os.Exists(d, \"{nme}\"), Os.IsFile(d + \"/{nme}\"), Os.FileSize(d + \"/{nme}\"))")
        if r.random() < 0.7:
            L(f"   Os.Rename(d + \"/{names[0]}\", d + \"/z_{names[0]}\")")
            L(f"   println(Os.Exists(d, \"{names[0]}\"), Os.Exists(d, \"z_{names[0]}\"))")
        if r.random() < 0.5:
            L(f"   Os.Copy(d + \"/z_{names[0]}\", d + \"/copy.txt\")")
        L("   let const l: list[str] = Os.ListNames(d)")
        L("   println(length(l))")
        L("   Os.RmDir(d, true)")
        L("   println(Os.IsDir(d))")
        key = f"S19_FUZZ_{r.randint(0, 999)}"
        L(f"   let const e0: str | None = Os.Env(\"{key}\")")
        L("   println(e0 is None)")
        L(f"   Os.SetEnv(\"{key}\", \"{r.choice(['x', 'yy', '42'])}\")")
        L(f"   let const e: str | None = Os.Env(\"{key}\")")
        L("   if e is not None: { println(e) }")
        L(f"   println(length(Os.Cwd()) > 0, Os.Console(\"exit {r.randint(0, 3)}\"))")
        for _ in range(r.randint(2, 4)):
            ts = r.choice(["0", "86400", "1700000000", "951782400", "1234567890.5", "31536000"])
            fm = r.choice(["%Y-%m-%d", "%H:%M:%S", "%A", "%j", "%Y"])
            L(f"   println(Time.Format({ts}, \"{fm}\"))")
        for _ in range(r.randint(2, 5)):
            x = r.choice(["0", "1", "-2", "0.5", "3.75", "10"])
            L(f"   println(Math.Arcsinh({x}), Math.Arccosh({r.choice(['1', '2', '3.5', '10'])}), Math.Arctanh({r.choice(['0', '0.5', '-0.25'])}))")
            iv = r.choice(["1234", "-77", "15", "999999"])
            pw = r.choice(["0", "1", "2", "-1", "0.5", "3"])
            L(f"   let const q{self.nm()}: int | float = Math.RoundToPower({iv}, {pw})")
            L(f"   println(q{self.n}, typeof(q{self.n}))")
            fv = r.choice(["12.34", "-0.56", "1e3", "7.5"])
            L(f"   let const w{self.nm()}: float = Math.RoundToPower({fv}, {pw})")
            L(f"   println(w{self.n})")
        L("}")
        return "\n".join(out) + "\n"


class GL:
    """stage S21: library calls through the typed entry points (Math, Time.Format, Os, System, Regex) with random arguments, domain errors included
    (negative Sqrt / Log, Clamp with lo > hi, bad bases and colors, bad patterns, missing files), every call inside its own try so the error text is compared too"""
    def __init__(self, rng):
        self.r = rng

    def num(self):
        r = self.r
        return r.choice(["0", "1", "-1", "2", "-7", "16", "27", "100", "0.0", "0.5", "-0.5", "2.0", "-2.5", "3.14159", "1e10", "1e-5", "-1e300", "1e300", "123456789"])

    def program(self):
        r = self.r
        out = ["#mode=strict", "~ generated: stage S21", "import Math", "import Os", "import Time", "import System", "import Regex", "define function main() -> None: {"]
        L = out.append
        un = ["Sqrt", "Cbrt", "Sgn", "Sign", "RadToDeg", "DegToRad", "Sin", "Cos", "Tan", "Sinh", "Cosh", "Tanh", "Arcsin", "Arccos", "Arctan", "Arcsinh", "Arccosh", "Arctanh", "Log", "Log2", "Log10", "Exp"]
        for k in range(r.randint(8, 16)):
            c = r.random()
            if c < 0.45:
                call = f"Math.{r.choice(un)}({self.num()})"
            elif c < 0.55:
                call = f"Math.{r.choice(['Atan2', 'Hypot'])}({self.num()}, {self.num()})"
            elif c < 0.62:
                call = f"Math.Lerp({self.num()}, {self.num()}, {self.num()})"
            elif c < 0.68:
                call = f"Math.MapRange({self.num()}, {self.num()}, {self.num()}, {self.num()}, {self.num()})"
            elif c < 0.74:
                v = r.choice(["1", "5", "15", "-3", "9"])
                call = f"Math.Clamp({v}, {r.choice(['0', '3', '10'])}, {r.choice(['4', '8', '2', '-5'])})" if r.random() < 0.5 else f"Math.Clamp({r.choice(['0.5', '-1.5', '9.0'])}, {r.choice(['0.0', '1.0', '5.0'])}, {r.choice(['2.0', '4.5', '-1.0'])})"
            elif c < 0.78:
                call = f"Math.IsPrime({r.choice(['0', '1', '2', '97', '100', '7919', '-5', '1000000007'])})"
            elif c < 0.83:
                call = f"Math.ConvertToBase(\"{r.choice(['ff', '101', 'zz', '7', '', 'Z9'])}\", {r.choice(['2', '8', '10', '16', '36', '1', '37'])}, {r.choice(['2', '10', '16', '36', '0'])})"
            elif c < 0.87:
                call = f"Time.Format({r.choice(['0', '86400', '1700000000', '951782400', '1234567890.5', '-1'])}, \"{r.choice(['%Y-%m-%d', '%H:%M', '%A', '%j', '%%'])}\")"
            elif c < 0.91:
                call = f"Regex.{r.choice(['match', 'search', 'find_all'])}(\"{r.choice(['a+b', '[0-9]+', '(a)(b)?', '*', '(', 'x.z', '\\\\d'])}\", \"{r.choice(['aab', 'x1y22', 'xyz', '', 'ab'])}\")"
            elif c < 0.94:
                call = f"Regex.replace(\"{r.choice(['a', '[0-9]+', '(', 'o+'])}\", \"{r.choice(['banana', 'x1y22', 'foo'])}\", \"{r.choice(['_', '<$&>', ''])}\")"
            elif c < 0.97:
                call = f"System.Color(\"hi\", \"{r.choice(['red', 'green', 'reset', 'pink', 'white'])}\")"
            else:
                call = r.choice(["Os.IsDir(\".\")", "Os.IsFile(\".\")", "Os.Exists(\".\", \"nope\")", "Os.FileSize(\"/no/such/file\")", "Os.IsFile(\"/etc/hostname\")", "System.Platform()"])
            L(f"   try: {{ println({call}) }} catch Error as e do: {{ println(e.message) }}")
            if r.random() < 0.3 and call.startswith("Math.") and not any(w in call for w in ("Sgn", "Sign", "IsPrime", "Clamp(1", "ConvertToBase")):
                L(f"   try: {{ let const v{k}: float = {call}\n   println(v{k} * 2.0, typeof(v{k})) }} catch Error as e do: {{ println(e.message) }}")
        L("}")
        return "\n".join(out) + "\n"


class GQ:
    """stage S22: float / int ranges as values (list, sum, min, max, `is in`, methods), FileStream handles in a scratch folder (writes, reads, replace, clear,
    close and use after close, missing files, a handle dropped by a function), and destructor timing (several objects in frames, blocks and calls)"""
    def __init__(self, rng):
        self.r = rng
        self.n = 0

    def nm(self, p):
        self.n += 1
        return f"{p}{self.n}"

    def rest(self, out, L, mode, d):
        r = self.r
        for k in range(r.randint(2, 5) if mode == "range" else 0):
            kind = r.choice(["int", "float", "fstep", "call", "callf"])
            a, b = r.randint(-3, 3), r.randint(4, 9)
            if kind == "int":
                e = f"{a}..{b}" if r.random() < 0.5 else f"{a}...{b}..{r.choice([1, 2, 3])}"
            elif kind == "float":
                e = f"{a}.0...{b}.0..{r.choice(['0.5', '1.5', '2.0'])}"
            elif kind == "fstep":
                e = f"{a}...{b}..{r.choice(['0.5', '0.25', '2.5'])}"
            elif kind == "call":
                e = f"range({a}, {b}, {r.choice([1, 2])})"
            else:
                e = f"range({a}.5, {b}.0, {r.choice(['0.5', '1.25'])})"
            v = self.nm("rg")
            L(f"   let const {v} := {e}")
            L(f"   println({v}, list({v}), sum({v}), min({v}), max({v}))")
            L(f"   println({v}.min(), {v}.max(), {r.choice(['0.5', '1', '2.5', '3'])} is in {v})")
        if mode == "file":
            return self.files(out, L, d)
        L("}")
        return "\n".join(out) + "\n"

    def files(self, out, L, d):
        r = self.r
        L(f"   Os.MkDir(\"{d}\")")
        L(f"   Os.Make(\"{d}\", \"a.txt\")")
        L(f"   let const fh := FileStream.open(\"{d}/a.txt\")")
        for k in range(r.randint(3, 9)):
            c = r.random()
            if c < 0.25:
                L(f"   fh.write({r.choice(['"x\\n"', '"line"', '7', '2.5', 'true', '"a b\\n"'])})")
            elif c < 0.4:
                L("   println(fh.read())")
            elif c < 0.5:
                L(f"   println(fh.read_lines({r.choice(['', 'true', 'false'])}))")
            elif c < 0.58:
                L(f"   fh.write(\"fresh\", {r.choice(['true', 'false'])})")
            elif c < 0.64:
                L("   fh.clear()")
            elif c < 0.72:
                L("   println(length(fh.read()), fh.is_open())")
            elif c < 0.8:
                L("   fh.close()")
            elif c < 0.9:
                L("   try: { fh.write(\"z\") } catch Error as e do: { println(typeof(e), e.message) }")
            else:
                L(f"   try: {{ let const g := FileStream.open(\"{d}/{r.choice(['a.txt', 'nope.txt'])}\")\n   println(g.read())\n   g.close() }} catch Error as e do: {{ println(typeof(e), e.message) }}")
        L("   try: { fh.close() } catch Error as e do: { println(e.message) }")
        L(f"   println(Os.FileSize(\"{d}/a.txt\"))")
        L(f"   Os.RmDir(\"{d}\", true)")
        L("}")
        return "\n".join(out) + "\n"

    def program(self):
        r = self.r
        dk = r.randint(0, 10 ** 9)
        d = f"fz22_{dk}"
        mode = r.choice(["range", "file", "dtor", "dtor"])  # a destructor program must be free of anything that can fail (checkDestructors), so the modes are separate
        out = ["#mode=strict", "~ generated: stage S22"]
        if mode != "dtor":
            out += ["import FileStream", "import Os", "define function main() -> None: {"]
        else:
            out += ["define class Res: {", "   #public:",
               "      define function __construct__(name: str) -> object: { let self.name : str = name\n         println(\"open\", name) }",
               "      define function __destruct__() -> None: { println(\"close\", self.name) }",
               "      define function show() -> None: { println(\"using\", self.name) }",
               "   #protected:", "   #private:", "}"]
        L = out.append
        if mode != "dtor":
            return self.rest(out, L, mode, d)
        # ---- destructor functions: only objects, println, calls of other generated functions (nothing that can fail)
        nf = r.randint(1, 4)
        fnames = [f"fn{i}" for i in range(nf)]
        for i, fn in enumerate(fnames):
            L(f"define function {fn}(const k: int) -> None: {{")
            objs = []
            for j in range(r.randint(0, 3)):
                v = f"_o{j}"
                L(f"   let const {v} : Res = Res(\"{fn} o{j} \" + string(k))")
                objs.append(v)
                c = r.random()
                if c < 0.3 and objs:
                    L(f"   {r.choice(objs)}.show()")
                elif c < 0.5 and i + 1 < nf:
                    L(f"   {fnames[i + 1]}(k + {j})")
                elif c < 0.7:
                    L(f"   println(\"{fn} step {j}\", k)")
            if r.random() < 0.5:
                L(f"   if k > {r.randint(0, 3)}: {{")
                for j in range(r.randint(1, 3)):
                    L(f"      let const _b{j} : Res = Res(\"{fn} block {j}\")")
                L(f"      println(\"{fn} in block\")")
                L("   }")
            if r.random() < 0.4:
                L(f"   for const i in 0..{r.randint(1, 3)} do: {{")
                for j in range(r.randint(1, 2)):
                    L(f"      let const _l{j} : Res = Res(\"{fn} loop {j} \" + string(i))")
                L("   }")
            if i + 1 < nf and r.random() < 0.5:
                L(f"   {fnames[i + 1]}(k + 10)")
            L(f"   println(\"end {fn}\")")
            L("}")
        L("define function main() -> None: {")
        # ---- destructor calls from main
        for k in range(r.randint(1, 3)):
            L(f"   {r.choice(fnames)}({r.randint(0, 4)})")
        for j in range(r.randint(0, 3)):
            L(f"   let const _m{j} : Res = Res(\"main {j}\")")
        L("   println(\"end main\")")
        L("}")
        return "\n".join(out) + "\n"


class GR:
    """stage S20: references that can die. A local list / dict of scalars with `let q: T = @l[i]` references, statements that shrink, reorder or
    rebind it (pop, sort, insert, clear, delete, reverse, `l = ...`, `l += ...`) between reads and writes of the references (println, typeof,
    `q = v`), dict entries whose key is deleted or whose dict is rebound, and reference loops over dict entries and several lists"""
    def __init__(self, rng):
        self.r = rng
        self.n = 0

    def nm(self, p):
        self.n += 1
        return f"{p}{self.n}"

    def vals(self, ty):
        r = self.r
        return {"int": lambda: str(r.randint(-5, 20)), "float": lambda: r.choice(["0.5", "1.5", "2.25", "-3.0"]), "bool": lambda: r.choice(["true", "false"])}[ty]()

    def lst(self, L, ty):
        r = self.r
        l = self.nm("l")
        k = r.randint(2, 5)
        L(f"   let {l}: list[{ty}] = [{', '.join(self.vals(ty) for _ in range(k))}]")
        qs = []
        size = k
        for _ in range(r.randint(1, 3)):
            q = self.nm("q")
            i = r.choice([0, 1, size - 1, -1])
            L(f"   let {q}: {ty} = @{l}[{i}]")
            qs.append(q)
        for _ in range(r.randint(3, 8)):
            c = r.random()
            if c < 0.3:
                L(f"   println({', '.join(r.sample(qs, r.randint(1, len(qs))))}, {l})")
            elif c < 0.4:
                L(f"   println(typeof({r.choice(qs)}))")
            elif c < 0.55:
                L(f"   {r.choice(qs)} = {self.vals(ty)}")
            elif c < 0.62:
                L(f"   {l}.append({self.vals(ty)})")
                size += 1
            elif c < 0.66:
                L(f"   {l} += [{self.vals(ty)}]")
                size += 1
            elif c < 0.70:
                L(f"   {l} = [{self.vals(ty)}, {self.vals(ty)}, {self.vals(ty)}]")
                size = 3
            elif c < 0.74 and size > 0:
                L(f"   {l}.pop()")
                size -= 1
            elif c < 0.78:
                L(f"   {l}.insert(0, {self.vals(ty)})")
                size += 1
            elif c < 0.82:
                L(f"   {l}.sort()")
            elif c < 0.86:
                L(f"   {l}.reverse()")
            elif c < 0.89 and size > 0:
                L(f"   delete {l}[0]")
                size -= 1
            elif c < 0.92:
                L(f"   {l}.clear()")
                size = 0
            else:
                L(f"   println({l}, length({l}))")
        L(f"   println({l})")

    def dct(self, L, ty):
        r = self.r
        d = self.nm("d")
        keys = ["a", "b", "c", "e"]
        items = ", ".join('"%s": %s' % (k, self.vals(ty)) for k in keys[:3])
        L(f"   let {d}: dict[str, {ty}] = {{{items}}}")
        qs = []
        for _ in range(r.randint(1, 2)):
            q = self.nm("r")
            L(f"   let {q}: {ty} = @{d}[\"{r.choice(keys[:3])}\"]")
            qs.append(q)
        for _ in range(r.randint(3, 7)):
            c = r.random()
            if c < 0.3:
                L(f"   println({', '.join(qs)})")
            elif c < 0.4:
                L(f"   println(typeof({r.choice(qs)}))")
            elif c < 0.55:
                L(f"   {r.choice(qs)} = {self.vals(ty)}")
            elif c < 0.65:
                L(f"   {d}[\"{r.choice(keys)}\"] = {self.vals(ty)}")
            elif c < 0.75:
                L(f"   {d} = {{\"a\": {self.vals(ty)}, \"b\": {self.vals(ty)}}}")
            elif c < 0.85:
                L(f"   delete {d}[\"{r.choice(keys[:2])}\"]" if False else f"   println(length({d}))")
            else:
                L(f"   println(length({d}))")
        L(f"   println({d})")

    def loops(self, L):
        r = self.r
        n = self.nm("x")
        L(f"   let {n}: list[int] = [{', '.join(str(r.randint(-9, 9)) for _ in range(r.randint(1, 4)))}]")
        m = self.nm("y")
        L(f"   let {m}: list[int] = [{', '.join(str(r.randint(-9, 9)) for _ in range(r.randint(1, 4)))}]")
        L(f"   for @a, {r.choice(['@', ''])}b in {n}, {m} do: {{ a = a {r.choice(['+', '-', '*'])} b }}")
        L(f"   println({n}, {m})")
        d = self.nm("d")
        L(f"   let {d}: dict[str, int] = {{\"a\": {r.randint(1, 9)}, \"b\": {r.randint(1, 9)}}}")
        L(f"   for k, @v in {d} do: {{ v = v {r.choice(['+', '*'])} {r.randint(1, 9)} }}")
        L(f"   println({d})")

    def program(self):
        r = self.r
        out = ["#mode=strict", "~ generated: stage S20", "define function main() -> None: {"]
        L = out.append
        for _ in range(r.randint(2, 4)):
            c = r.random()
            if c < 0.45:
                self.lst(L, r.choice(["int", "int", "float", "bool"]))
            elif c < 0.8:
                self.dct(L, r.choice(["int", "int", "float", "bool"]))
            else:
                self.loops(L)
        L("}")
        return "\n".join(out) + "\n"


class GK:
    """stage S23: reference programs. Each block is a function of its own (a function that calls other functions loses its element references): aliases with writes,
    reseating and redeclared names, `@l[i]` / `@o.f` arguments, reference loops over lists of lists / strings / objects / literals, const references (ConstError),
    functions that return a reference parameter, errors the VM raises for references (string / range / set loops, `x = @x`, references into tuples and strings),
    references into a list that shrinks (dead references read NoType), and main with a parameter"""
    def __init__(self, rng):
        self.r = rng
        self.n = 0

    def nm(self, p):
        self.n += 1
        return f"{p}{self.n}"

    def num(self):
        return str(self.r.randint(-9, 40))

    def exp(self, names):
        r = self.r
        a = r.choice(names + [self.num()])
        b = r.choice(names + [self.num()])
        return f"{a} {r.choice(['+', '-', '*'])} {b}"

    def blk_alias(self, out):
        r = self.r
        f = self.nm("alias")
        L = out.append
        L(f"define function {f}() -> None: {{")
        L(f"   let x : int = {self.num()}")
        L(f"   let y : int = {self.num()}")
        L("   let r : int = @x")
        L(f"   r = {self.exp(['x', 'y', 'r'])}")
        L("   println(x, y, r)")
        if r.random() < 0.6:
            L("   r = @y")
            L(f"   r = {self.exp(['x', 'y', 'r'])}")
            L("   println(x, y, r)")
        if r.random() < 0.5:
            L("   let rr : int = @r")
            L(f"   rr += {self.num()}")
            L("   println(x, y, r, rr)")
        if r.random() < 0.4:
            L(f"   let x : int = {self.num()}")
            L(f"   r = {self.num()}")
            L("   println(x, y, r)")
        if r.random() < 0.5:
            L("   let a : list[int] = [1, 2]")
            L("   let b : list[int] = [3]")
            L("   let la : list[int] = @a")
            L(f"   la.append({self.num()})")
            if r.random() < 0.5:
                L("   la = @b")
                L(f"   la.append({self.num()})")
            L("   println(a, b)")
        if r.random() < 0.4:
            L('   let s : str = "ab"')
            L("   let t : str = @s")
            L(f'   t = t + "{r.choice(["!", "?", "z"])}"')
            L("   println(s, t)")
        if r.random() < 0.3:
            L(f"   let f1 : float = {r.randint(1, 9)}.5")
            L("   let g1 : float = @f1")
            L("   g1 = g1 * 2.0")
            L("   println(f1, g1)")
        L("}")
        return f

    def blk_args(self, out):
        r = self.r
        f = self.nm("args")
        L = out.append
        n = r.randint(2, 4)
        L(f"define function {f}() -> None: {{")
        L(f"   let l : list[int] = {[r.randint(-5, 20) for _ in range(n)]}")
        L("   let fl : list[float] = [1.5, 2.5, 3.5]")
        L("   let a : Cell = Cell()")
        for _ in range(r.randint(2, 5)):
            c = r.random()
            if c < 0.25:
                L(f"   bump(@l[{r.randint(0, n - 1)}])")
            elif c < 0.45:
                L(f"   exchange(@l[{r.randint(0, n - 1)}], @l[{r.randint(0, n - 1)}])")
            elif c < 0.55:
                L(f'   try: {{ bump(@l[{r.randint(n, n + 3)}]) }} catch IndexError as e do: {{ println("idx", e.message) }}')
            elif c < 0.65:
                L(f"   scale(@fl[{r.randint(0, 2)}])")
            elif c < 0.8:
                L(f"   bump(@a.{r.choice(['balance', 'extra'])})")
            elif c < 0.9:
                L(f"   a.adjust(a.balance, {self.num()})")
            else:
                L(f"   a.adjust(@a.balance, {self.num()})")
            L("   println(l, fl, a.balance, a.extra)")
        L("}")
        return f

    def blk_loops(self, out):
        r = self.r
        f = self.nm("loops")
        L = out.append
        L(f"define function {f}() -> None: {{")
        L(f"   let rows : list[list[int]] = {[[r.randint(0, 9) for _ in range(r.randint(1, 3))] for _ in range(r.randint(1, 3))]}")
        L('   let words : list[str] = ["a", "bb", "c"]')
        L("   let ps : list[Cell] = [Cell(), Cell()]")
        for _ in range(r.randint(2, 4)):
            c = r.random()
            if c < 0.2:
                L(f"   for @row in rows do: {{ row.append({self.num()}) }}")
            elif c < 0.35:
                L(f"   for @row in rows do: {{ for @cell in row do: {{ cell = {self.exp(['cell'])} }} }}")
            elif c < 0.45:
                L(f"   for @row in rows do: {{ row = [{self.num()}] }}")
            elif c < 0.55:
                L(f"   for row in rows do: {{ for @cell in row do: {{ cell = {self.num()} }} }}")
            elif c < 0.65:
                L('   for @w in words do: { w = w + "!" }')
            elif c < 0.72:
                L("   for @w in words do: { w.upper() }")
            elif c < 0.8:
                L(f"   for @p in ps do: {{ p = Cell() p.balance = {self.num()} }}")
            elif c < 0.87:
                L("   for @a, @b in [1, 2, 3], [4, 5] do: { a = a + b  println(a, b) }")
            elif c < 0.94:
                L("   for @a in [1.5, 2.5] do: { a = a * 2.0  println(a) }")
            else:
                L(f"   for p in ps do: {{ p.balance += {self.num()} }}")
            L("   println(rows, words, ps[0].balance, ps[1].balance)")
        L("}")
        return f

    def blk_const(self, out):
        r = self.r
        f = self.nm("const")
        L = out.append
        L(f"define function {f}() -> None: {{")
        L(f"   let const k : int = {self.num()}")
        L(f"   let const cl : list[int] = {[r.randint(0, 9) for _ in range(r.randint(1, 3))]}")
        L('   let const cs : str = "hey"')
        L("   let ck : int = @k")
        L("   let ccl : list[int] = @cl")
        L("   let ccs : str = @cs")
        L("   let a : int = 1")
        L("   let ra : int = @a")
        for _ in range(r.randint(2, 4)):
            c = r.random()
            if c < 0.2:
                L(f"   try: {{ ck = {self.num()} }} catch ConstError as e do: {{ println(e.message) }}")
            elif c < 0.4:
                L(f"   try: {{ ccl.append({self.num()}) }} catch ConstError as e do: {{ println(e.message) }}")
            elif c < 0.5:
                L("   try: { ccs.upper() } catch ConstError as e do: { println(e.message) }")
            elif c < 0.7:
                L("   println(isConst(a), isConst(k), isConst(ra), isConst(ck), ck + 1, length(ccl), ccl[0], ccs)")
            else:
                L(f"   ra = {self.num()}")
                L("   println(a)")
        L("}")
        return f

    def blk_ret(self, out):
        r = self.r
        f = self.nm("ret")
        L = out.append
        L(f"define function {f}() -> None: {{")
        L(f"   let x : int = {self.num()}")
        L(f"   let y : int = {self.num()}")
        for _ in range(r.randint(2, 4)):
            c = r.random()
            if c < 0.3:
                L("   let q : int = larger(@x, @y)")
                L(f"   q = {self.num()}")
                L("   println(x, y, q)")
            elif c < 0.5:
                L("   let c : int = $larger(@x, @y)")
                L(f"   c = {self.num()}")
                L("   println(x, y, c)")
            elif c < 0.7:
                L("   println(pass_on(@x), x)")
            elif c < 0.85:
                L("   let p : int = pass_on(@y)")
                L("   p += 1")
                L("   println(y)")
            else:
                L('   try: { let z : int = bad() println(z) } catch OwnershipError as e do: { println("caught", e.message) }')
        L("}")
        return f

    def blk_err(self, out):
        r = self.r
        f = self.nm("err")
        L = out.append
        L(f"define function {f}() -> None: {{")
        L('   let s : str = "abc"')
        L("   let st : set[int] = {1, 2}")
        L('   let d : dict[str, int] = {"a": 1}')
        L("   let t : tuple[int, int] = (1, 2)")
        L("   let x : list[int] = [1]")
        L("   let n : int = 4")
        for _ in range(r.randint(2, 4)):
            c = r.choice(["str", "range", "set", "dict", "self", "selfi", "tupref", "strref"])
            if c == "str":
                L("   try: { for @c in s do: { println(c) } } catch TypeError as e do: { println(e.message) }")
            elif c == "range":
                L(f"   try: {{ for @c in range({r.randint(1, 4)}) do: {{ println(c) }} }} catch TypeError as e do: {{ println(e.message) }}")
            elif c == "set":
                L("   try: { for @c in st do: { println(c) } } catch TypeError as e do: { println(e.message) }")
            elif c == "dict":
                L("   try: { for @c in d do: { println(c) } } catch OwnershipError as e do: { println(e.message) }")
            elif c == "self":
                L("   try: { x = @x } catch RuntimeError as e do: { println(e.message) }")
            elif c == "selfi":
                L("   try: { n = @n } catch RuntimeError as e do: { println(e.message) }")
            elif c == "tupref":
                L("   try: { let u := @t[0]  println(u) } catch OwnershipError as e do: { println(e.message) }")
            else:
                L("   try: { let u := @s[1]  println(u) } catch OwnershipError as e do: { println(e.message) }")
        L("   println(x, n)")
        L("}")
        return f

    def blk_dead(self, out):
        r = self.r
        f = self.nm("dead")
        L = out.append
        L(f"define function {f}() -> None: {{")
        L(f"   let l : list[int] = {[r.randint(0, 9) for _ in range(r.randint(3, 5))]}")
        L(f"   let q : int = @l[{r.randint(0, 2)}]")
        for _ in range(r.randint(1, 3)):
            c = r.random()
            if c < 0.3:
                L("   l.pop()")
            elif c < 0.5:
                L(f"   l.append({self.num()})")
            elif c < 0.65:
                L(f"   q = {self.num()}")
            elif c < 0.8:
                L("   l.clear()")
            else:
                L("   l.sort()")
            L("   println(l, q, typeof(q))")
        L("}")
        return f

    def program(self):
        r = self.r
        mainp = r.choice(["", "", "", "*args: str", "const w: list[str]", "const w: list[str], n: int = 2", "const a: int"])
        out = ["#mode=strict", "~ generated: stage S23",
               "define class Cell: {", "   #public:",
               "      define function __construct__() -> object: { let self.balance : int = 100  let self.extra : int = 7 }",
               "      define function adjust(@v: int, d: int) -> None: { v += d }",
               "   #private:", "   #protected:", "}",
               "define function bump(@x: int) -> None: { x += 1 }",
               "define function scale(@x: float) -> None: { x = x * 2.0 }",
               "define function exchange(@a: int, @b: int) -> None: {", "   let t : int = a", "   a = b", "   b = t", "}",
               "define function larger(@a: int, @b: int) -> @int(): {", "   if a > b: return a", "   return b", "}",
               "define function pass_on(@a: int) -> int: { return @a }",
               "define function bad() -> @int(): { let z : int = 5  return z }"]
        fns = []
        for _ in range(r.randint(2, 5)):
            blk = r.choice([self.blk_alias, self.blk_args, self.blk_loops, self.blk_const, self.blk_ret, self.blk_err, self.blk_dead])
            start = len(out)
            fns.append(blk(out))
            # the checker's name tables (isConst, const references) are per program: give every block names of its own
            tag = f"_{len(fns)}"
            names = re.compile(r"\b(x|y|r|rr|a|b|la|s|t|f1|g1|l|fl|rows|words|ps|k|cl|cs|ck|ccl|ccs|ra|q|c|p|z|st|d|u|n|row|cell|w)\b")
            for i in range(start, len(out)):
                if not out[i].startswith("define function"):
                    out[i] = names.sub(lambda m: m.group(1) + tag, out[i])
        out.append(f"define function main({mainp}) -> None: {{")
        if mainp.startswith("*"):
            out.append("   println(length(args))")
        elif mainp.startswith("const w"):
            out.append("   println(w, length(w))")
        elif mainp.startswith("const a"):
            out.append("   println(a)")
        for fn in fns:
            out.append(f"   {fn}()")
        out.append("}")
        return "\n".join(out) + "\n"


class GJ:
    """stage S24: references that the native backend checks: reference loops over a list the body changes (appends, stores, kills: pop / clear / sort / insert / remove), functions that
    return an element reference (the caller then shrinks, grows, reassigns the list), `@` arguments to plain parameters, reference errors (slices, bool index, `x[i] = @y`),
    `for @v in <tuple>`"""
    def __init__(self, rng):
        self.r = rng
        self.n = 0

    def nm(self, p):
        self.n += 1
        return f"{p}{self.n}"

    def num(self):
        return str(self.r.randint(-9, 40))

    def lst(self, kind=None):
        r = self.r
        kind = kind or r.choice(["int", "int", "int", "float", "bool"])
        k = r.randint(1, 4)
        if kind == "int":
            return kind, "[" + ", ".join(self.num() for _ in range(k)) + "]", lambda: self.num()
        if kind == "float":
            return kind, "[" + ", ".join(str(r.randint(0, 9)) + "." + str(r.randint(0, 9)) for _ in range(k)) + "]", lambda: str(r.randint(0, 9)) + "." + str(r.randint(0, 9))
        return kind, "[" + ", ".join(r.choice(["true", "false"]) for _ in range(k)) + "]", lambda: r.choice(["true", "false"])

    def blk_loop_grow(self, out):
        r = self.r
        f, l, v = self.nm("grow"), self.nm("l"), self.nm("v")
        kind, init, val = self.lst()
        L = out.append
        L(f"define function {f}() -> None: {{")
        L(f"   let {l} : list[{kind}] = {init}")
        L(f"   for @{v} in {l} do: {{")
        for _ in range(r.randint(1, 3)):
            c = r.random()
            if c < 0.3:
                L(f"      if length({l}) < {r.randint(3, 8)}: {l}.append({val()})")
            elif c < 0.45:
                L(f"      if length({l}) < {r.randint(3, 8)}: {l}.extend([{val()}, {val()}])")
            elif c < 0.7:
                L(f"      {l}[{r.randint(0, 2) if r.random() < 0.5 else 0}] = {val()}" if kind != "bool" else f"      {l}[0] = {val()}")
            elif c < 0.85:
                L(f"      {v} = {val()}")
            else:
                L(f"      println({v}, typeof({v}), length({l}))")
        L(f"      if length({l}) > 9: break")
        L("   }")
        L(f"   println({l})")
        L("}")
        return f

    def blk_loop_dies(self, out):
        r = self.r
        f, l, v = self.nm("dies"), self.nm("l"), self.nm("v")
        kind, init, val = self.lst("int" if self.r.random() < 0.6 else None)
        L = out.append
        L(f"define function {f}() -> None: {{")
        L(f"   let {l} : list[{kind}] = {init}")
        L(f"   for @{v} in {l} do: {{")
        L(f"      println({v})")
        op = r.choice(["pop", "clear", "sort", "reverse", "insert", "remove", "unique"])
        if op == "pop":
            L(f"      if length({l}) > 0: {l}.pop()")
        elif op == "clear":
            L(f"      {l}.clear()")
        elif op == "sort":
            L(f"      {l}.sort()")
        elif op == "reverse":
            L(f"      {l}.reverse()")
        elif op == "insert":
            L(f"      if length({l}) < 6: {l}.insert(0, {val()})")
        elif op == "remove":
            L(f"      if length({l}) > 1: {l}.remove({l}[0])")
        else:
            L(f"      {l}.unique()")
        L(f"      println(typeof({v}))")
        if r.random() < 0.6:
            L(f"      {v} = {val()}")
            L(f"      println({v})")
        L("   }")
        L(f"   println({l})")
        L("}")
        return f

    def blk_ret(self, out):
        r = self.r
        f, l, q, g = self.nm("ret"), self.nm("l"), self.nm("q"), self.nm("pick")
        kind, init, val = self.lst()
        L = out.append
        use_i = r.random() < 0.5
        out.append(f"define function {g}(@p: list[{kind}], i: int) -> {kind}: {{ return @p[i] }}" if use_i else f"define function {g}(@p: list[{kind}]) -> @{kind}(): {{ return p[0] }}")
        L(f"define function {f}() -> None: {{")
        L(f"   let {l} : list[{kind}] = {init}")
        idx = r.randint(0, 5)
        L(f"   let {q} : {kind} = {g}(@{l}, {idx})" if use_i else f"   let {q} : {kind} = {g}(@{l})")
        L(f"   println({q})")
        for _ in range(r.randint(1, 4)):
            c = r.random()
            if c < 0.2:
                L(f"   {l}.append({val()})")
            elif c < 0.35:
                L(f"   if length({l}) > 0: {l}.pop()")
            elif c < 0.45:
                L(f"   {l}.clear()")
            elif c < 0.55:
                L(f"   {l}.sort()")
            elif c < 0.65:
                L(f"   {l} = [{val()}]")
            elif c < 0.75:
                L(f"   if length({l}) > 0: delete {l}[0]")
            elif c < 0.85:
                L(f"   {q} = {val()}")
            else:
                L(f"   println({l}, {q}, typeof({q}))")
        L(f"   println({l}, {q}, typeof({q}))")
        L("}")
        return f

    def blk_err(self, out):
        r = self.r
        f, l = self.nm("err"), self.nm("l")
        L = out.append
        L(f"define function {f}() -> None: {{")
        L(f"   let {l} : list[int] = [1, 2, 3]")
        for _ in range(r.randint(2, 4)):
            c = r.random()
            if c < 0.2:
                a, b = r.randint(0, 3), r.randint(0, 4)
                L(f"   try: {{ let c := @{l}[{a}..{b}]  println(c) }} catch TypeError as e do: {{ println(\"caught\", e.message) }}")
            elif c < 0.35:
                L(f"   try: {{ let c : int = @{l}[true]  println(c) }} catch TypeError as e do: {{ println(\"caught\", e.message) }}")
            elif c < 0.6:
                a, b = r.randint(0, 4), r.randint(0, 4)
                L(f"   try: {{ {l}[{a}] = @{l}[{b}]  println({l}) }} catch Error as e do: {{ println(\"caught\", e.message) }}")
            elif c < 0.8:
                L(f"   println(typeof(@{l}), isConst(@{l}), isLocked(@{l}))")
            else:
                L(f"   {l}.append({self.num()})")
        L("}")
        return f

    def blk_atparam(self, out):
        r = self.r
        f, x, s, h = self.nm("atp"), self.nm("x"), self.nm("s"), self.nm("h")
        L = out.append
        out.append(f"define function {h}(a: int, b: str) -> int: {{ a = a + {self.num()}  b = b + \"!\"  return a }}")
        L(f"define function {f}() -> None: {{")
        L(f"   let {x} : int = {self.num()}")
        L(f"   let {s} : str = \"s\"")
        for _ in range(r.randint(2, 4)):
            c = r.random()
            if c < 0.25:
                L(f"   {h}(@{x}, {s})")
            elif c < 0.5:
                L(f"   {h}({x}, @{s})")
            elif c < 0.75:
                L(f"   println({h}(@{x}, @{s}))")
            else:
                L(f"   {h}({x}, {s})")
            L(f"   println({x}, {s})")
        L("}")
        return f

    def blk_tuple(self, out):
        r = self.r
        f, t, v = self.nm("tup"), self.nm("t"), self.nm("v")
        L = out.append
        L(f"define function {f}() -> None: {{")
        L(f"   let {t} := ({self.num()}, {self.num()}, {self.num()})")
        L(f"   for @{v} in {t} do: {{ println({v}, isConst({v})) }}")
        if r.random() < 0.6:
            L(f"   try: {{ for @{v}2 in {t} do: {{ {v}2 = {self.num()} }} }} catch ConstError as e do: {{ println(\"caught\", e.message) }}")
        L(f"   println({t})")
        L("}")
        return f

    def program(self):
        r = self.r
        out = ["#mode=strict", "~ generated: stage S24"]
        fns = []
        for _ in range(r.randint(2, 5)):
            blk = r.choice([self.blk_loop_grow, self.blk_loop_grow, self.blk_loop_dies, self.blk_loop_dies, self.blk_ret, self.blk_ret, self.blk_err, self.blk_atparam, self.blk_tuple])
            fns.append(blk(out))
        out.append("define function main() -> None: {")
        for fn in fns:
            out.append(f"   {fn}()")
        out.append("}")
        return "\n".join(out) + "\n"


class GH:
    """stage S25: `skip` with a computed count, calls in top-level initialisers, `s[i] = c` on strings and `t[i] = v` on tuples, `is` against type names and between objects,
    functions defined in functions, caught errors against error classes, `return @g[i]` of a global list, int comprehensions that overflow (typed let, return, println)"""
    BIG = ["4611686018427387904", "9223372036854775807", "3037000500", "-4611686018427387905"]

    def __init__(self, rng):
        self.r = rng
        self.n = 0
        self.tops = []  # top-level statements that go after every function
        self.globs = []  # top-level declarations that go before the functions

    def nm(self, p):
        self.n += 1
        return f"{p}{self.n}"

    def num(self, lo=-9, hi=40):
        return str(self.r.randint(lo, hi))

    def blk_skip(self, out):
        r = self.r
        f, n, st = self.nm("sk"), self.nm("n"), self.nm("st")
        coll = r.choice(['["a", "b", "c", "d", "e", "f"]', "[1, 2, 3, 4, 5, 6, 7]", '"abcdefg"', "{1, 2, 3, 4, 5}", "(7, 8, 9, 10, 11)", "0..9", "2...12...3", "9...0...-2", "0..9", "[1, 2, 3, 4, 5, 6, 7].append(1)"])
        if coll.endswith(".append(1)"):
            coll = "[1, 2, 3, 4, 5, 6, 7]"
        expr = r.choice([f"{st} - 1", f"{st} * 2", f"-{r.randint(1, 3)}", f"{st} - {r.randint(0, 4)}", f"{st} * {r.choice(self.BIG[:2])}", f"{r.choice(self.BIG)}", f"{st} + {st}", "0", f"-{st}"])
        L = out.append
        L(f"define function {f}() -> None: {{")
        L(f"   let {n} : int = 0")
        L(f"   let {st} : int = {r.randint(1, 3)}")
        L(f"   for it in {coll} do: {{")
        L(f"      {n} += 1")
        L(f"      if {n} > 14: break")
        L("      print(it, \"\")")
        L(f"      if {n} % {r.randint(1, 3)} === 0: skip {expr}")
        L("   }")
        L("   println(\"\")")
        if r.random() < 0.4:
            L(f"   for a, b in [1, 2, 3, 4, 5], [6, 7, 8, 9, 10] do: {{")
            L(f"      {n} += 1")
            L(f"      if {n} > 30: break")
            L(f"      print(a, b, \"\")")
            L(f"      skip {st} - 1")
            L("   }")
            L("   println(\"\")")
        L("}")
        return f

    def blk_stredit(self, out):
        r = self.r
        f, s, t = self.nm("se"), self.nm("s"), self.nm("t")
        L = out.append
        L(f"define function {f}() -> None: {{")
        L(f"   let {s} : str = {r.choice(['\"abcdef\"', '\"x\"', '\"\"', '\"hello world\"'])}")
        L(f"   let {t} : str = {s}")
        for _ in range(r.randint(2, 5)):
            idx = r.choice([str(r.randint(-8, 8)), "0", "-1", "length(" + s + ") - 1", "length(" + s + ")"])
            val = r.choice(['"z"', '"Q"', '""', '"ab"', '"é"', '" "'])
            L(f"   try: {{ {s}[{idx}] = {val} }} catch Error as e do: {{ println(e.message) }}")
            L(f"   println({s}, {t}, length({s}))")
        if r.random() < 0.5:
            L(f"   let r{s} : str = @{s}")
            L(f"   try: {{ r{s}[0] = \"R\" }} catch Error as e do: {{ println(e.message) }}")
            L(f"   println({s}, r{s})")
        L("}")
        return f

    def blk_tuple(self, out):
        r = self.r
        f, t = self.nm("tu"), self.nm("t")
        L = out.append
        L(f"define function {f}() -> None: {{")
        L(f"   let {t} : tuple[int, int] = ({self.num()}, {self.num()})")
        for _ in range(r.randint(1, 3)):
            L(f"   try: {{ {t}[{r.randint(0, 1)}] = {self.num()} }} catch Error as e do: {{ println(e.message) }}")
        L(f"   println({t})")
        L("}")
        return f

    def blk_istype(self, out):
        r = self.r
        f = self.nm("it")
        vals = [("int", "3"), ("float", "1.5"), ("bool", "true"), ("str", '"x"'), ("list[int]", "[1, 2]"), ("dict[str, int]", '{"a": 1}'), ("tuple[int, int]", "(1, 2)"), ("set[int]", "{1, 2}")]
        names = ["int", "float", "bool", "str", "string", "list", "dict", "tuple", "set"]
        L = out.append
        L(f"define function {f}() -> None: {{")
        for ty, v in r.sample(vals, r.randint(2, 4)):
            x = self.nm("v")
            L(f"   let {x} : {ty} = {v}")
            ns = r.sample(names, 4)
            L("   println(" + ", ".join(f"{x} is {k}" if r.random() < 0.7 else f"{x} is not {k}" for k in ns) + ")")
        L("}")
        return f

    def blk_objs(self, out):
        r = self.r
        f, c = self.nm("ob"), self.nm("C")
        out.insert(1, f"define class {c}: {{\n   #public:\n      define function __construct__(v: int) -> object: {{ let self.v : int = v }}\n   #private:\n   #protected:\n}}\ndefine class {c}D: inherits {c}: {{\n   #public:\n   #private:\n   #protected:\n}}")
        L = out.append
        L(f"define function {f}() -> None: {{")
        L(f"   let a : {c} = {c}({self.num()})")
        L(f"   let b : {c} = a")
        L(f"   let c1 : {c} = $a")
        L(f"   let d : {c} = {c}D({self.num()})")
        L(f"   let e : {c} = d")
        L(f"   println(a is b, a is c1, b is not c1, d is e, e is a, a is {c}, d is {c}D, a is {c}D, d is {c})")
        L("}")
        return f

    def blk_nested(self, out):
        r = self.r
        f, g, h = self.nm("ne"), self.nm("in"), self.nm("fa")
        L = out.append
        L(f"define function {f}(n: int) -> int: {{")
        L(f"   define function {g}(x: int) -> int: {{ return x * {self.num(1, 5)} + {self.num(0, 9)} }}")
        L(f"   define function {h}(k: int) -> int: {{")
        L(f"      if k <= 1: {{ return 1 }}")
        L(f"      return k + {h}(k - 1)")
        L("   }")
        L("   let t : int = 0")
        L(f"   for i in 0..n do: {{ t += {g}(i) + {h}(i) }}")
        L("   return t")
        L("}")
        L(f"define function {f}_main() -> None: {{ println({f}({r.randint(0, 6)})) }}")
        return f + "_main"

    def blk_errors(self, out):
        r = self.r
        f = self.nm("er")
        throws = ['throw IndexError, "i"', 'throw KeyError, "k"', 'throw ValueError, "v"', 'throw TypeError, "t"', 'println([1][5])', 'println(1 / 0)', 'throw RuntimeError, "r"']
        names = ["IndexError", "LookupError", "Error", "KeyError", "ValueError", "TypeError", "RuntimeError", "DivisionByZeroError"]
        L = out.append
        L(f"define function {f}() -> None: {{")
        for _ in range(r.randint(1, 3)):
            L(f"   try: {{ {r.choice(throws)} }} catch Error as e do: {{")
            ns = r.sample(names, 4)
            L("      println(" + ", ".join(f"e is {k}" if r.random() < 0.7 else f"e is not {k}" for k in ns) + ", e.__class_name__)")
            L("   }")
        L("}")
        return f

    def blk_globelem(self, out):
        r = self.r
        f, g, w = self.nm("slot"), self.nm("tbl"), self.nm("gl")
        kind = r.choice(["int", "float"])
        vals = [self.num(0, 9) if kind == "int" else f"{r.randint(0, 9)}.{r.randint(0, 9)}" for _ in range(r.randint(2, 5))]
        self.globs.append(f"let {g} : list[{kind}] = [{', '.join(vals)}]")
        L = out.append
        L(f"define function {f}(i: int) -> {kind}: {{ return @{g}[i] }}")
        L(f"define function {w}() -> None: {{")
        for _ in range(r.randint(2, 4)):
            c = r.random()
            if c < 0.4:
                L(f"   try: {{ let s : {kind} = {f}({r.randint(-6, 6)}) s = {vals[0]} println(s, {g}) }} catch Error as e do: {{ println(e.message) }}")
            elif c < 0.6:
                L(f"   try: {{ let s := {f}({r.randint(0, 2)}) s = {vals[-1]} println(s, {g}) }} catch Error as e do: {{ println(e.message) }}")
            elif c < 0.8:
                L(f"   try: {{ {g}[{r.randint(0, 3)}] = {vals[0]} println({g}, {f}({r.randint(0, 2)})) }} catch Error as e do: {{ println(e.message) }}")
            else:
                L(f"   println(length({g}), {g}[0])")
        L("}")
        return w

    def blk_topcall(self, out):
        r = self.r
        f, g = self.nm("mk"), self.nm("tg")
        out.append(f"define function {f}(n: int) -> int: {{")
        out.append(f"   println(\"{f}\", n)")
        out.append(f"   return n * {self.num(1, 5)} + {self.num(0, 9)}")
        out.append("}")
        self.tops.append(f"let {g} : int = {f}({self.num()})")
        if r.random() < 0.5:
            self.tops.append(f"let {g}b := {f}({g}) + 1")
        w = self.nm("tc")
        out.append(f"define function {w}() -> None: {{ println({g}) }}")
        return w

    def blk_comp(self, out):
        r = self.r
        f, l = self.nm("cp"), self.nm("l")
        els = ", ".join(r.choice(self.BIG + [self.num(0, 9)] * 3) for _ in range(r.randint(1, 3)))
        k = r.choice(["2", "4", "x", "3", "x + 1"])
        L = out.append
        L(f"define function {f}(l: list[int]) -> list[int]: {{ return [x * {k} for x in l] }}")
        w = self.nm("cw")
        L(f"define function {w}() -> None: {{")
        L(f"   let {l} : list[int] = [{els}]")
        L(f"   try: {{ let a : list[int] = [x * {k} for x in {l}] println(a) }} catch Error as e do: {{ println(e.message) }}")
        L(f"   try: {{ println({f}({l})) }} catch Error as e do: {{ println(e.message) }}")
        L(f"   println([x * {k} for x in {l}])")
        L("}")
        return w

    def program(self):
        r = self.r
        out = ["#mode=strict", "~ generated: stage S25"]
        fns = []
        for _ in range(r.randint(2, 5)):
            blk = r.choice([self.blk_skip, self.blk_skip, self.blk_stredit, self.blk_stredit, self.blk_tuple, self.blk_istype, self.blk_objs, self.blk_nested, self.blk_errors, self.blk_globelem, self.blk_topcall, self.blk_comp, self.blk_comp])
            fns.append(blk(out))
        head = out[:2] + self.globs
        body = out[2:]
        # class definitions inserted at index 1 by blk_objs stay in front
        res = head + body + self.tops
        res.append("define function main() -> None: {")
        for fn in fns:
            res.append(f"   {fn}()")
        res.append("}")
        return "\n".join(res) + "\n"


class GVec:
    """LT3 programs: vectors (int and float vectors of known dimension: literals, copies, element writes, + - * /, comparisons, `is in`, sum / max / min, dimension / magnitude / unitVec /
    dot / cross / projectOnto, expand / shrink / vector_reversal, loops by value and by reference, errors caught) and tuples that hold lists (const / `$` copies, element methods)."""

    def __init__(self, rng):
        self.r = rng
        self.n = 0

    def nm(self, p):
        self.n += 1
        return f"{p}{self.n}"

    def ilit(self, lo=-9, hi=9):
        return str(self.r.randint(lo, hi))

    def flit(self):
        return f"{self.r.randint(-9, 9)}.{self.r.randint(0, 9)}"

    def vlit(self, fl, d):
        return "<" + ", ".join(self.flit() if fl else self.ilit() for _ in range(d)) + ">"

    def program(self):
        r = self.r
        out = ["#mode=strict", "~ generated: vectors"]
        L = out.append
        L("define function main() -> None: {")
        iv, fv = [], []   # (name, dim)
        def pick(fl):
            pool = fv if fl else iv
            return r.choice(pool) if pool else None
        def new(fl, init=None):
            d = r.randint(1, 4) if init is None else init
            n = self.nm("fv" if fl else "iv")
            how = r.random()
            ty = "vector[float]" if fl else "vector[int]"
            if how < 0.5:
                L(f"   let {n} : {ty} = {self.vlit(fl, d)}")
            elif how < 0.7 and (fv if fl else iv):
                src = r.choice(fv if fl else iv)
                L(f"   let {n} : {ty} = $" + src[0])
                d = src[1]
            elif how < 0.85 and (fv if fl else iv):
                src = r.choice(fv if fl else iv)
                L(f"   let {n} : {ty} = " + src[0])
                d = src[1]
            else:
                L(f"   let {n} := {self.vlit(fl, d)}")
            (fv if fl else iv).append((n, d))
            return (n, d)
        for _ in range(r.randint(1, 3)):
            new(False)
        if r.random() < 0.6:
            new(True)
        for _ in range(r.randint(6, 14)):
            c = r.random()
            fl = bool(fv) and r.random() < 0.4
            a = pick(fl)
            if a is None:
                continue
            an, ad = a
            if c < 0.12:
                L(f"   println({an}, length({an}), typeof({an}), {an}[{r.randint(-ad, ad - 1)}])")
            elif c < 0.22:
                same = [x for x in (fv if fl else iv) if x[1] == ad and x[0] != an]
                if same:
                    b = r.choice(same)[0]
                    op = r.choice(["+", "-"])
                    L(f"   println({an} {op} {b}, {an} === {b}, {an} !== {b}, {an} < {b}, {an} >= {b}, {an} == {b})")
                else:
                    L(f"   println({an} === {an}, {an} <= {an})")
            elif c < 0.30:
                k = self.flit() if fl else self.ilit()
                if fl:
                    L(f"   println({an} * {self.ilit(-3, 3)}, {self.ilit(-3, 3)} * {an}, {an} * {self.flit()}, {an} / {r.randint(1, 4)}, {an} / {self.flit().lstrip('-0') or '1.5'})")
                else:
                    L(f"   println({an} * {self.ilit(-3, 3)}, {self.ilit(-3, 3)} * {an})")
            elif c < 0.38:
                i = r.choice([0, ad - 1, ad, -1, -ad - 1])
                v = self.flit() if fl else self.ilit()
                L(f"   try: {{ {an}[{i}] = {v} println({an}) }} catch IndexError as e do: {{ println(e.message) }}")
            elif c < 0.46:
                L(f"   println({an}.dimension(), {an}.magnitude(), {r.randint(-3, 3)} is in {an}, {self.flit()} is not in {an})")
            elif c < 0.52 and not fl:
                L(f"   println(sum({an}), max({an}), min({an}))")
            elif c < 0.58:
                same = [x for x in (fv if fl else iv) if x[1] == ad]
                b = r.choice(same)[0]
                L(f"   println({an}.dot({b}))")
            elif c < 0.64:
                L(f"   try: {{ println({an}.unitVec()) }} catch Error as e do: {{ println(e.message) }}")
            elif c < 0.70:
                other = r.choice(iv)
                L(f"   try: {{ println({an}.cross({other[0]})) }} catch Error as e do: {{ println(e.message) }}")
            elif c < 0.74:
                L(f"   try: {{ println({an}.projectOnto({self.vlit(fl, ad)})) }} catch Error as e do: {{ println(e.message) }}")
            elif c < 0.80:
                L(f"   {an}.vector_reversal()")
                L(f"   println({an})")
            elif c < 0.84 and not fl:
                k = r.randint(0, 2)
                L(f"   try: {{ {an}.expand({k}) println({an}, {an}.dimension()) }} catch Error as e do: {{ println(e.message) }}")
                iv[iv.index((an, ad))] = (an, ad + k)
            elif c < 0.88 and not fl:
                k = r.randint(0, 3)
                L(f"   try: {{ {an}.shrink({k}) println({an}, {an}.dimension()) }} catch Error as e do: {{ println(e.message) }}")
                if ad - k >= 1:
                    iv[iv.index((an, ad))] = (an, ad - k)
            elif c < 0.93:
                L(f"   for q in {an} do: {{ print(q * 2, \"\") }}")
                L("   println(\"\")")
            elif c < 0.97 and not fl:
                k = r.randint(1, 5)
                L(f"   for @q in {an} do: {{ q = q + {k} }}")
                L(f"   println({an})")
            else:
                same = [x for x in (fv if fl else iv) if x[1] != ad]
                if same:
                    b = r.choice(same)[0]
                    L(f"   try: {{ println({an} + {b}) }} catch Error as e do: {{ println(e.message) }}")
        L("}")
        return "\n".join(out) + "\n"


# ---------------------------------------------------------------------------------------------------- fixed-width numbers (--fixed)
FX_INT = ["int8", "int16", "int32", "int64", "uint8", "uint16", "uint32", "uint64"]
FX_ALL = FX_INT + ["float32", "float64"]
FX_SUF = {"int8": "i8", "int16": "i16", "int32": "i32", "int64": "i64", "uint8": "u8", "uint16": "u16", "uint32": "u32", "uint64": "u64", "float32": "f32", "float64": "f64"}
FX_RANGE = {}
for _k in FX_INT:
    _b = int(re.sub(r"\D", "", _k))
    FX_RANGE[_k] = (-(1 << (_b - 1)), (1 << (_b - 1)) - 1) if _k[0] == "i" else (0, (1 << _b) - 1)
FX_F32 = ["0.0", "1.0", "1.5", "0.1", "0.3", "3.4e38", "1e-45", "16777216.0", "16777217.0", "33554431.0", "2.5", "100.0", "7.25", "0.7", "1e10", "123.456"]
FX_F64 = ["0.0", "1.0", "0.1", "0.2", "2.5", "1e300", "1.7976931348623157e308", "5e-324", "123456789.123456789", "9007199254740993.0", "1e15", "1e16", "3.0", "0.7", "255.0", "1e22"]


FX_LK = ["int8", "int16", "int32", "uint8", "uint16", "uint32", "uint64", "float32"]  # list element kinds the native backend takes (int64 / float64 lists stay on the VM)


class GFx:
    """Random fixed-width arithmetic: every checkpoint is a typed expression over variables and suffix literals of one kind, with conversions between kinds,
    printed inside try/catch (OverflowError texts and positions, division by zero, shifts, conversions). VM output against native output."""

    def __init__(self, rng):
        self.r = rng
        self.vars = {}
        self.lists = {}
        self.funcs = []
        self.n = 0

    def tmp(self):
        self.n += 1
        return f"v{self.n}"

    def edge_int(self, k):
        lo, hi = FX_RANGE[k]
        c = [lo, hi, 0, 1, 2, 3, hi - 1, lo + 1, hi // 2, hi // 2 + 1, self.r.randint(lo, hi), self.r.randint(lo, hi), 7, 10, 100, 127, 128, 255, 256, 65535]
        if lo < 0:
            c += [-1, -2, -7, lo // 2]
        v = self.r.choice(c)
        return min(max(v, lo), hi)

    def lit(self, k):
        if k in FX_INT:
            v = self.edge_int(k)
            return f"({v}{FX_SUF[k]})" if v < 0 else f"{v}{FX_SUF[k]}"
        s = self.r.choice(FX_F32 if k == "float32" else FX_F64)
        if self.r.random() < 0.3:
            s = "-" + s
        return f"({s}{FX_SUF[k]})" if s[0] == "-" else f"{s}{FX_SUF[k]}"

    def var(self, k):
        c = [n for n, kk in self.vars.items() if kk == k]
        return self.r.choice(c) if c else self.lit(k)

    def small(self, k):  # an exponent / shift count literal of kind k (suffix: a NumberExpr)
        return f"{self.r.choice([0, 1, 2, 3, 4, 7, 8, 9, 15, 16, 31, 32, 63, 64])}{FX_SUF[k]}" if k in FX_INT else self.lit(k)

    def fits_small(self, k, v):
        lo, hi = FX_RANGE[k]
        return lo <= v <= hi

    def e(self, k, d):
        r = self.r
        if d <= 0 or r.random() < 0.22:
            return self.var(k) if r.random() < 0.6 else self.lit(k)
        isf = k in ("float32", "float64")
        c = r.random()
        fs = [f for f, kk in self.funcs if kk == k]
        if fs and c < 0.08:
            return f"{r.choice(fs)}({self.e(k, d - 1)}, {self.e(k, d - 1)})"
        c = r.random()
        if c < 0.12:  # conversion from another kind
            k2 = r.choice(FX_ALL)
            return f"{k}({self.e(k2, d - 1)})"
        if c < 0.18 and not isf and k != "int64":
            pass
        if k == "float64" and c < 0.28:
            k2 = r.choice(FX_ALL)
            return f"({self.e(k2, d - 1)} / {self.e(k2, d - 1)})"
        if k == "int64" and c < 0.28:
            k2 = r.choice(FX_INT)
            return f"({self.e(k2, d - 1)} // {self.e(k2, d - 1)})"
        if c < 0.36 and (k in FX_INT and k[0] == "i" or isf):
            return f"(-{self.e(k, d - 1)})"
        if c < 0.40 and not isf:
            return f"(!!{self.e(k, d - 1)})"
        if c < 0.52 and not isf:
            m = r.choice(["wrapping_add", "wrapping_sub", "wrapping_mul", "saturating_add", "saturating_sub", "saturating_mul"])
            return f"({self.e(k, d - 1)}).{m}({self.e(k, d - 1)})"
        if c < 0.56 and not isf:
            m = r.choice(["wrapping_neg", "saturating_neg"])
            return f"({self.e(k, d - 1)}).{m}()"
        if c < 0.60 and not isf:
            return f"({self.e(k, d - 1)}).wrapping_shl({self.small('uint8')})"
        ops = ["+", "-", "*", "%", "+", "-", "*"]
        if isf:
            ops += ["**"]
        else:
            ops += ["&&", "||", "^^", "<<", ">>", "**"]
        op = r.choice(ops)
        a = self.e(k, d - 1)
        if op == "**":
            b = self.small(k) if (isf or k[0] == "u" or True) else self.e(k, d - 1)
            if isf:
                b = self.e(k, d - 1) if r.random() < 0.5 else b
            elif k[0] == "u" and r.random() < 0.5:
                b = self.e(k, d - 1)
            else:
                b = f"{r.choice([0, 1, 2, 3, 5])}{FX_SUF[k]}"
        elif op in ("<<", ">>"):
            b = f"{r.choice([0, 1, 2, 3, 7, 8, 15, 16, 31, 32, 63, 64])}{FX_SUF[k]}" if r.random() < 0.7 else self.e(k, d - 1)
        else:
            b = self.e(k, d - 1)
        return f"({a} {op} {b})"

    def lstmt(self):
        r = self.r
        if not self.lists:
            return None
        ln = r.choice(sorted(self.lists))
        k = self.lists[ln]
        e = lambda: self.e(k, r.choice([0, 1, 2]))
        idx = lambda: r.choice(["0", "1", "2", "3", "-1", "-2", "5", "9"])
        c = r.random()
        if c < 0.10:
            body = f"{ln}.append({e()})"
        elif c < 0.18:
            body = f"println({ln})"
        elif c < 0.26:
            body = f"{ln}[{idx()}] = {e()}"
        elif c < 0.34:
            body = f"{ln}[{idx()}] {r.choice(['+=', '-=', '*='])} {e()}"
        elif c < 0.42:
            body = f"println({ln}[{idx()}], length({ln}))"
        elif c < 0.48:
            body = f"println({ln}.pop())"
        elif c < 0.54:
            body = f"{ln}.insert({idx()}, {e()})"
        elif c < 0.60:
            body = f"{ln}.{r.choice(['sort', 'reverse'])}()"
        elif c < 0.66:
            body = f"println({ln}.contains({e()}))"
        elif c < 0.72:
            body = f"let cp: list[{k}] = {ln}.copy()\n      cp.append({e()})\n      println({ln}, cp)"
        elif c < 0.77:
            body = f"println({ln} + {ln})"
        elif c < 0.82:
            body = f"println({ln}[0..2], {ln}[1..3])"
        elif c < 0.87:
            body = f"println(sorted({ln}), reversed({ln}))"
        elif c < 0.93:
            body = f"let acc: {k} = {self.lit(k)}\n      for x in {ln} do: {{ acc {r.choice(['+=', '-=', '*='])} x }}\n      println(acc)"
        elif c < 0.96 and k != "float32":
            body = f"println({ln} === {ln}.copy(), {ln} !== [{e()}])"
        else:
            body = f"println(tot_{k}({ln}))"
        return f"   try: {{\n      {body}\n   }} catch Error as e do: {{ println(\"E\", e.message, e.line, e.col) }}\n"

    def stmt(self):
        r = self.r
        if self.lists and r.random() < 0.3:
            return self.lstmt()
        c = r.random()
        k = r.choice(FX_ALL)
        d = r.choice([1, 2, 2, 3])
        if c < 0.40:
            body = f"println({self.e(k, d)})"
        elif c < 0.52:
            k2 = r.choice(FX_INT if r.random() < 0.7 else FX_ALL)
            fl = k2 in ("float32", "float64")
            ks = [x for x in FX_ALL if (x in ("float32", "float64")) == fl] if r.random() < 0.5 else [k2]
            k3 = r.choice(ks)
            op = r.choice(["<", "<=", ">", ">=", "===", "!=="])
            if op in ("===", "!=="):
                k3 = k3 if r.random() < 0.8 else r.choice(FX_ALL)
            body = f"println({self.e(k2, d - 1)} {op} {self.e(k3, d - 1)})"
        elif c < 0.66:
            vs = [n for n, kk in self.vars.items() if kk == k]
            if not vs:
                return None
            v = r.choice(vs)
            ops = ["+=", "-=", "*=", "%="] + ([] if k in ("float32", "float64") else ["&&=", "||=", "^^=", "<<=", ">>="])
            op = r.choice(ops)
            rhs = self.e(k, d - 1)
            if op in ("<<=", ">>="):
                rhs = f"{r.choice([0, 1, 2, 3, 7, 8, 15, 16, 31, 32, 63, 64])}{FX_SUF[k]}"
            body = f"{v} {op} {rhs}\n      println({v})"
        elif c < 0.72:
            return None  # the checker refuses ++ / -- on fixed-width numbers
        elif c < 0.80:
            e = self.e(k, d - 1)
            body = f"println(string({e}), typeof({e}), f\"<{{{e}}}>\", {e} is {k}, \"s=\" + string({e}))"
        elif c < 0.88 and k in FX_INT:
            m = r.choice(["checked_add", "checked_sub", "checked_mul", "overflowing_add", "overflowing_sub", "overflowing_mul"])
            body = f"println(({self.e(k, d - 1)}).{m}({self.e(k, d - 1)}))"
        elif c < 0.90 and k in FX_INT:
            body = f"println(({self.e(k, d - 1)}).{r.choice(['checked_neg', 'overflowing_neg'])}())"
        elif c < 0.93 and k in FX_INT:
            body = f"println(({self.e(k, d - 1)}).{r.choice(['checked_shl', 'overflowing_shl'])}({self.small('uint8')}))"
        else:
            e = self.e(k, d - 1)
            body = f"println(int({e}), float({e}), bool({e}))"
        return f"   try: {{\n      {body}\n   }} catch Error as e do: {{ println(\"E\", e.message, e.line, e.col) }}\n"

    def program(self):
        r = self.r
        head = "#mode=strict\n"
        funcs = ""
        # a few typed functions
        self.funcs = []
        for i in range(r.randint(0, 2)):
            k = r.choice(FX_ALL)
            saved = dict(self.vars)
            self.vars = {"p": k, "q": k}
            ex = self.e(k, 2)
            self.vars = saved
            funcs += f"define function f{i}(p: {k}, q: {k}) -> {k}: {{\n   return {ex}\n}}\n"
            self.funcs.append((f"f{i}", k))
        body = ""
        used = set()
        for j in range(r.randint(0, 3)):
            lk = r.choice(FX_LK)
            n = f"L{j}"
            self.lists[n] = lk
            used.add(lk)
            body += f"   let {n}: list[{lk}] = [{', '.join(self.lit(lk) for _ in range(r.randint(0, 4)))}]\n"
        for lk in sorted(used):
            funcs += f"define function tot_{lk}(xs: list[{lk}]) -> {lk}: {{\n   let t: {lk} = {self.lit(lk)}\n   for x in xs do: {{ t += x }}\n   return t\n}}\n"
        for k in FX_ALL:
            for j in range(r.choice([0, 1, 1, 2])):
                n = f"{k[0]}{k[-2:]}{j}"
                self.vars[n] = k
                body += f"   let {n}: {k} = {self.lit(k)}\n"
        for n, k in list(self.vars.items()):
            pass
        for fn, k in self.funcs:
            body += f"   println({fn}({self.e(k, 1)}, {self.e(k, 1)}))\n" if False else ""
        for _ in range(r.randint(10, 22)):
            s = self.stmt()
            if s:
                body += s
        return head + funcs + "define function main() -> None: {\n" + body + "}\n"


# ---------------------------------------------------------------------------------------------------------------- --share
# N5 (D202): one sharing route per program. A container (list, dict, set, object) travels from a source (variable, field, method result,
# element, `?:`, and / or, closure, tuple, loop variable, parameter) into a sink (variable, list / dict / tuple element, field, argument),
# one alias is changed and all of them are printed. With --ymm the driver runs the VM, and `-t` whenever the strict backend says no:
# the two outputs must be equal (or `-t` must stop with an error). A difference is a wrong-output shape.
SH_KINDS = {  # kind: (type, literal, empty literal, mutate statement of {x}, field, element type for display)
    "list": ("list[int]", "[1, 2]", "[]", "{x}.append(9)", "fl"),
    "dict": ("dict[str, int]", '{"a": 1}', "{}", '{x}["z"] = 9', "fd"),
    "set": ("set[int]", "{1, 2}", "{1} - {1}", "{x}.add(9)", "fs"),
    "obj": ("Box", "Box(1)", "Box(0)", "{x}.n = 9", "fo"),
    "ll": ("list[list[int]]", "[[1], [2]]", "[]", "{x}[0].append(9)", "fll"),
    "ld": ("list[dict[str, int]]", '[{"a": 1}]', "[]", '{x}[0]["z"] = 9', "fld"),
    "dl": ("dict[str, list[int]]", '{"a": [1]}', "{}", '{x}["a"].append(9)', "fdl"),
    "lb": ("list[Box]", "[Box(1), Box(2)]", "[]", "{x}[0].n = 9", "flb"),
}


class GSh:
    def head(self, k):  # a Holder with the one field kind this program shares
        T, lit, empty, mut, fld = SH_KINDS[k]
        init = {"fl": "[1, 2]", "fd": '{"a": 1}', "fs": "{1, 2}", "fo": "Box(1)", "fll": "[[1], [2]]", "fld": '[{"a": 1}]', "fdl": '{"a": [1]}', "flb": "[Box(1), Box(2)]"}[fld]
        return f"""#mode=strict
define class Box: {{
   #public:
      define function __construct__(n: int) -> object: {{ let self.n: int = n }}
      define function __display__() -> str: {{ return "B" + string(self.n) }}
   #protected:
   #private:
}}
define class Holder: {{
   #public:
      define function __construct__() -> object: {{ let self.{fld}: {T} = {init} }}
      define function g{fld[1:]}() -> {T}: {{ return self.{fld} }}
      define function me() -> Holder: {{ return self }}
   #protected:
   #private:
}}
"""

    poison = False  # --poison: a dead `int(input())` makes the strict backend refuse every program, so the old backend builds all of them

    def __init__(self, rng):
        self.r = rng

    def program(self):
        r = self.r
        k = r.choice(list(SH_KINDS))
        T, lit, empty, mut, fld = SH_KINDS[k]
        src = r.choice(["var", "field", "method", "chain", "elem", "dval", "tern", "tern2", "or", "and", "closure", "closure_v", "tuple", "tupvar", "loop", "param", "ident", "fresh"])
        sink = r.choice(["let", "inferred", "list", "dict", "tuple", "field", "append", "dset", "arg", "union", "ternlet", "listlist"])
        who = r.choice(["sink", "src", "both"])
        if sink == "tuple": who = "src"  # a tuple makes its elements const
        self.tag = f"{k}_{src}_{sink}_{who}"
        pre, E = [], "v"
        if src == "var": E = "v"
        elif src == "field": E = f"h.{fld}"
        elif src == "method": E = f"h.g{fld[1:]}()"
        elif src == "chain": E = f"h.me().g{fld[1:]}()"
        elif src == "elem": pre.append(f"let es: list[{T}] = [v]"); E = "es[0]"
        elif src == "dval": pre.append(f'let dv: dict[str, {T}] = {{"k": v}}'); E = 'dv["k"]'
        elif src == "tern": E = f"v if flag else other"
        elif src == "tern2": E = f"other if !flag else h.{fld}"
        elif src == "or": E = f"empty or v"
        elif src == "and": E = f"other and v"
        elif src == "closure": pre.append(f"let cl := define lambda function<<@v>>() -> {T}: {{ return v }}"); E = "cl()"
        elif src == "closure_v": pre.append(f"let cl := define lambda function<<v>>() -> {T}: {{ return v }}"); E = "cl()"
        elif src == "tuple": E = "(v, 1)[0]"
        elif src == "tupvar": pre.append(f"let tp: tuple[{T}, int] = (v, 1)"); E = "tp[0]"
        elif src == "loop":
            pre.append(f"let ll: list[{T}] = [v]"); pre.append(f"let lv: {T} = {empty}")
            pre.append("for x in ll do: { lv = x }"); E = "lv"
        elif src == "param": pre.append(f"define function pv(x: {T}) -> {T}: {{ return x }}"); E = "pv(v)"
        elif src == "ident": pre.append(f"define function idr(const x: {T}) -> {T}: {{ return x }}"); E = "idr(v)"
        elif src == "fresh": E = lit
        # sink: declarations, the access path of the sink, a display
        body = list(pre)
        if sink == "let": body.append(f"let a: {T} = {E}"); sp = "a"; disp = "a"
        elif sink == "inferred": body.append(f"let a := {E}"); sp = "a"; disp = "a"
        elif sink == "list": body.append(f"let a: list[{T}] = [{E}]"); sp = "a[0]"; disp = "a"
        elif sink == "listlist": body.append(f"let a: list[{T}] = [{E}, {E}]"); sp = "a[1]"; disp = "a"
        elif sink == "dict": body.append(f'let a: dict[str, {T}] = {{"k": {E}}}'); sp = 'a["k"]'; disp = "a"
        elif sink == "tuple": body.append(f"let a: tuple[{T}, int] = ({E}, 1)"); sp = "a[0]"; disp = "a"
        elif sink == "field": body.append(f"let h2 := Holder()"); body.append(f"h2.{fld} = {E}"); sp = f"h2.{fld}"; disp = f"h2.{fld}"
        elif sink == "append": body.append(f"let a: list[{T}] = []"); body.append(f"a.append({E})"); sp = "a[0]"; disp = "a"
        elif sink == "dset": body.append(f"let a: dict[str, {T}] = {{}}"); body.append(f'a["k"] = {E}'); sp = 'a["k"]'; disp = "a"
        elif sink == "arg":
            body.append(f"define function wrap(x: {T}) -> list[{T}]: {{ return [x] }}"); body.append(f"let a: list[{T}] = wrap({E})"); sp = "a[0]"; disp = "a"
        elif sink == "union": body.append(f"let a: {T} | None = {E}"); sp = "a"; disp = "a"
        elif sink == "ternlet": body.append(f"let a: {T} = {E} if flag else other"); sp = "a"; disp = "a"
        body = [b for b in body]
        funcs = [b for b in body if b.startswith("define function")]
        stm = [b for b in body if not b.startswith("define function")]
        lines = [self.head(k)]
        lines.extend(funcs)
        lines.append("define function main() -> None: {")
        lines.append(f"   let v: {T} = {lit}")
        lines.append(f"   let other: {T} = {lit}")
        lines.append(f"   let empty: {T} = {empty}")
        lines.append("   let flag: bool = true")
        lines.append("   let h := Holder()")
        if self.poison: lines.append("   if !flag: { let pz: int = int(input()) println(pz) }")
        for b in stm: lines.append("   " + b)
        if sink == "union":
            lines.append(f"   if a !== None: {{")
            if who in ("sink", "both"): lines.append("      " + mut.format(x="a"))
            lines.append("   }")
        elif who in ("sink", "both"):
            lines.append("   " + mut.format(x=sp))
        if who in ("src", "both"):
            lines.append("   " + mut.format(x=("v" if src in ("var", "elem", "dval", "tern", "or", "and", "closure", "closure_v", "tuple", "tupvar", "loop", "param", "ident") else f"h.{fld}")))
        lines.append(f"   println(v, other, h.{fld}, {disp})")
        lines.append("}")
        return "\n".join(lines) + "\n"

def share_main(a):
    """--share driver: VM output against the `-t` build, for every program the strict backend refuses."""
    import shutil, tempfile
    ymm = os.path.abspath(a.ymm) if a.ymm else None
    st = {"gen": 0, "checker": 0, "native": 0, "refused-built-equal": 0, "refused-error": 0, "WRONG": 0}
    reasons = {}
    errs = {}
    wrong = []
    for i in range(a.count):
        g = GSh(random.Random(a.seed * 1000003 + i))
        src = g.program()
        name = os.path.join(a.out, f"fsh_{a.seed}_{i}_{g.tag}.ymm")
        with open(name, "w") as f:
            f.write(src)
        st["gen"] += 1
        if not ymm:
            continue
        base = os.path.basename(name)
        vm = subprocess.run([ymm, "--quiet", base], cwd=a.out, capture_output=True, text=True, timeout=60, stdin=subprocess.DEVNULL)
        if vm.returncode != 0 or not vm.stdout:
            st["checker"] += 1
            os.remove(name)
            if a.verbose: print(base, vm.stderr[:200])
            continue
        p = subprocess.run([ymm, "--emit-cpp", "--strict-report", base, "-o", os.devnull], cwd=a.out, capture_output=True, text=True, stdin=subprocess.DEVNULL)
        rep = [l for l in p.stderr.split("\n") if l.startswith("strict-native")]
        if rep and "yes" in rep[0]:
            st["native"] += 1
            os.remove(name)
            continue
        key = re.sub(r" at \d+:\d+", "", rep[0][:100]) if rep else "?"
        exe = os.path.join(a.out, "bin_" + str(i))
        b = subprocess.run([ymm, "-t", base, "-o", exe], cwd=a.out, capture_output=True, text=True, stdin=subprocess.DEVNULL)
        if b.returncode != 0 or not os.path.exists(exe):
            st["refused-error"] += 1
            m = re.search(r"error\[unsupported\]: `ymm -t` cannot transpile this strict program: ([^.(]*)", b.stderr)
            ek = "error: " + (m.group(1)[:70] if m else "other: " + (b.stderr.strip().split("\n")[0][:70] if b.stderr.strip() else "?"))
            errs[ek] = errs.get(ek, 0) + 1
            if os.path.exists(exe + ".cpp"): os.remove(exe + ".cpp")
            os.remove(name)
            continue
        out = subprocess.run([exe], cwd=a.out, capture_output=True, text=True, timeout=60, stdin=subprocess.DEVNULL).stdout
        os.remove(exe)
        if os.path.exists(exe + ".cpp"): os.remove(exe + ".cpp")
        if out == vm.stdout:
            st["refused-built-equal"] += 1
            if a.keep: os.makedirs(os.path.join(a.out, "equal"), exist_ok=True); shutil.move(name, os.path.join(a.out, "equal", base))
            else: os.remove(name)
        else:
            st["WRONG"] += 1
            reasons[key] = reasons.get(key, 0) + 1
            wrong.append(base)
            with open(name + ".diff", "w") as f:
                f.write("VM:    " + vm.stdout + "BUILT: " + out + "reason: " + key + "\n")
    print(f"share seed {a.seed}: {st}", file=sys.stderr)
    for w in wrong: print("   WRONG", w, file=sys.stderr)
    for k, v in sorted(errs.items(), key=lambda kv: -kv[1]): print(f"   {v:4d} {k}", file=sys.stderr)
    for k, v in sorted(reasons.items(), key=lambda kv: -kv[1]): print(f"   {v:4d} {k}", file=sys.stderr)


class GF:
    """closures and references: lambdas that capture by value, copy, reference and const reference, kept in variables, fields, lists and dicts, which replace or drop
    themselves and each other while they run and change the bounds, lists and indexes of loops around them; `let r := @x` beside them. Texts are long enough for the heap."""
    CLS = """define class Box: {
#public:
   let self.n: int = 3
   let self.s: str = "the text of a box, long enough for the heap"
   let self.xs: list[int] = [1, 2, 3]
   let self.f: function[(int) -> int] = define lambda function(x: int) -> int: { return x }
   let self.fs: list[function[(int) -> int]] = []
   define function __construct__(const n: int) -> object: { self.n = n }
   define function bump(const d: int) -> int: {
      self.n = (self.n + d) % 9
      return self.n
   }
   define function reset() -> None: { self.f = define lambda function(x: int) -> int: { return x + 100 } }
   define function drop() -> None: { self.fs.clear() }
#protected:
#private:
}
define function junk(const k: int) -> int: {
   let const ts := ["texts that take the memory which was given back", "a moment ago, " + "z" * (30 + k)]
   return length(ts[k % 2])
}
define function put(slot: @function[(int) -> int], const k: int) -> None: { slot = define lambda function<<k>>(x: int) -> int: { return x * k } }
define function more(n: @int) -> None: { n = (n + 2) % 9 }"""
    TYPES = {"n": "I", "m": "I", "s": "S", "t": "S", "xs": "L", "ys": "L", "b": "O", "g": "F", "h": "F", "fs": "FL", "fd": "FD"}

    def __init__(self, rng):
        self.r = rng
        self.n = 0

    def nm(self, p):
        self.n += 1
        return f"{p}{self.n}"

    def pick(self, env, t):
        c = [v for v in env if self.TYPES[v] == t]
        return self.r.choice(c) if c else None

    def ie(self, env, d=1):
        r = self.r
        c = [str(r.randint(0, 6))]
        for v in env:
            t = self.TYPES[v]
            c += {"I": [v, v], "S": [f"length({v})"], "L": [f"length({v})", f"{v}[{r.randint(0, 2)}]"], "O": [f"{v}.n", f"length({v}.xs)", f"length({v}.s)"], "FL": [f"length({v})"]}.get(t, [])
        if "x" in self.loc:
            c += ["x", "x"]
        a = r.choice(c)
        if d and r.random() < 0.5:
            return f"({a} {r.choice(['+', '-', '*'])} {self.ie(env, 0)})"
        return a

    def se(self, env):
        r = self.r
        c = [f"\"{r.choice('abcdef') * r.randint(20, 40)}\""]
        for v in env:
            t = self.TYPES[v]
            c += {"S": [v, f"{v}[0:25] + string({self.ie(env, 0)})"], "O": [f"{v}.s", f"{v}.s[0:20] + \"!\""]}.get(t, [])
        return r.choice(c)

    def lam(self, env, depth):
        r = self.r
        caps, inner = [], []
        for v in r.sample(env, min(len(env), r.randint(1, 4))):
            t = self.TYPES[v]
            how = r.choice(["@", "@", "@", "", "", "$" if t in "SLO" and len(t) == 1 else ""])
            caps.append(how + v)
            inner.append(v)
        saved, self.loc = self.loc, {"x"}
        L = []
        L.append("if x <= 0: { return " + self.ie(inner) + " }")  # (every call passes a smaller x: no endless recursion)
        for _ in range(r.randint(1, 4)):
            L += self.stmt(inner, depth + 1, True)
        L.append(f"return ({self.ie(inner)} + junk(1)) % 50")
        self.loc = saved
        text = "\n".join(L)
        for i, c in enumerate(caps):  # `@x` of a name the body never changes is an error: `@const x`
            if c[0] == "@" and not re.search(rf"(?<!let )\b{c[1:]}(\.\w+)*(\[[^\]]*\])? = |@{c[1:]}\b|\b{c[1:]}\.((xs|fs)\.)?(append|pop|clear|bump|reset|drop)\(", text):
                caps[i] = "@const " + c[1:]
        head = f"define lambda function<<{', '.join(caps)}>>(x: int) -> int: {{"
        return [head] + ["   " + x for x in L] + ["}"]

    def put(self, pre, lam, post=""):
        return [pre + lam[0]] + lam[1:-1] + ["}" + post]

    def call(self, env, inlam):
        r = self.r
        arg = "x % 7 - 1" if inlam else str(r.randint(0, 2))
        c = []
        for v in env:
            t = self.TYPES[v]
            c += {"F": [f"{v}({arg})"] * 2, "O": [f"{v}.f({arg})", f"{v}.f({arg})", f"{v}.bump({arg})", f"{v}.fs[0]({arg})"], "FL": [f"{v}[{r.randint(0, 1)}]({arg})"], "FD": [f"{v}[\"{r.choice('ab')}\"]({arg})"]}.get(t, [])
        if not inlam:
            c += [f"{q}({arg})" for q in self.calls] * 3
        return r.choice(c) if c else None

    def stmt(self, env, depth, inlam):
        r = self.r
        if not inlam and self.refs and r.random() < 0.15:
            q = r.choice(self.refs)
            return [f"{q} = ({q} + {self.ie(env, 0)}) % 9"]
        k = r.randint(0, 21)
        n, s, xs, b, g, fs, fd = (self.pick(env, t) for t in ("I", "S", "L", "O", "F", "FL", "FD"))
        if k <= 1 and n:
            return [f"{n} = ({self.ie(env)}) % 9"]
        if k == 2 and s:
            return [f"{s} = {self.se(env)}"]
        if k in (3, 4) and xs:
            return [r.choice([f"{xs}.append({self.ie(env)} % 9)", f"{xs}.pop()", f"{xs} = [{self.ie(env, 0)}, 4, 5, 6]", f"{xs}[{r.randint(0, 3)}] = {self.ie(env, 0)}", f"{xs}.clear()"])]
        if k in (5, 6) and b:
            c = [[f"{b}.n = ({self.ie(env)}) % 9"], [f"{b}.s = {self.se(env)}"], [f"{b}.xs.append({self.ie(env, 0)} % 9)"], [f"{b}.xs = [7, 8]"], [f"{b}.reset()"], [f"{b}.drop()"], [f"{b} = Box({self.ie(env, 0)} % 9)"]]
            if depth < 2:
                c += [self.put(f"{b}.f = ", self.lam(env, depth)), self.put(f"{b}.fs.append(", self.lam(env, depth), ")"), self.put(f"{b}.fs = [", self.lam(env, depth), "]")]
            return r.choice(c)
        if k in (7, 8) and g:
            return self.put(f"{g} = ", self.lam(env, depth)) if depth < 2 else [f"put(@{g}, {r.randint(2, 5)})"]
        if k == 9 and fs:
            c = [[f"{fs}.clear()"], [f"{fs}.pop()"]] + ([self.put(f"{fs}.append(", self.lam(env, depth), ")"), self.put(f"{fs}[0] = ", self.lam(env, depth))] * 2 if depth < 2 else [])
            return r.choice(c)
        if k == 10 and fd:
            return self.put(f"{fd}[\"{r.choice('ab')}\"] = ", self.lam(env, depth)) if depth < 2 and r.random() < 0.7 else [f"{fd}.clear()"]
        if k == 11 and g:
            return [f"put(@{g}, {r.randint(2, 5)})"]
        if k == 12 and n:
            return [f"more(@{n})"]
        if k == 13 and n and not inlam:
            q = self.nm("r")
            if depth == 0:
                self.refs.append(q)
                self.moves.append((n, f"{q} = ({q} + {r.randint(1, 4)}) % 9"))
            return [f"let {q} := @{n}", f"{q} = ({q} + {r.randint(1, 4)}) % 9"]
        if k == 17 and depth == 0:  # a closure that is only called where it was made: it holds plain C++ references
            q = self.nm("q")
            L = self.put(f"let const {q} := ", self.lam([v for v in env if len(self.TYPES[v]) == 1], 1))
            self.calls.append(q)
            self.moves += [(v, f"acc = (acc + {q}({r.randint(1, 2)})) % 9") for v in env if f"@{v}" in L[0]]
            return L
        if k in (14, 15, 16) and depth < 2:
            c, i = self.nm("c"), self.nm("i")
            body = [f"{c} += 1", f"if {c} > 8: {{ break }}"]
            for _ in range(r.randint(1, 3)):
                body += self.stmt(env, depth + 1, inlam)
            heads = []
            if n:
                heads += [f"for const {i} in 0..{n} do: {{", f"for const {i} in 0..{n} do: {{", f"for const {i} in {n}...6 do: {{"]
            if xs:
                heads += [f"for const {i} in {xs} do: {{", f"for const {i} in 0..length({xs}) do: {{"]
                body.insert(2, f"{n or 'acc'} = ({n or 'acc'} + {xs}[{c} - 1]) % 9") if (n or not inlam) and r.random() < 0.4 else None
            if s:
                heads.append(f"for const {i} in 0..length({s}) do: {{")
            if b:
                heads += [f"for const {i} in 0..{b}.n do: {{", f"for const {i} in {b}.xs do: {{"]
            if not heads:
                return []
            if n or not inlam:
                body.append(f"{n or 'acc'} = ({n or 'acc'} + {i}) % 9")
            if not inlam and self.moves and r.random() < 0.6:  # the bound or the list of the loop changes under another name
                v, move = r.choice(self.moves)
                t = self.TYPES[v]
                heads = {"I": [f"for const {i} in 0..{v} do: {{"], "S": [f"for const {i} in 0..length({v}) do: {{"], "L": [f"for const {i} in 0..length({v}) do: {{", f"for const {i} in {v} do: {{"], "O": [f"for const {i} in 0..{v}.n do: {{"]}.get(t, heads)
                body = body[:2] + ([f"acc = (acc + {v}[{i}]) % 9"] if t == "L" and "0.." in heads[0] and r.random() < 0.5 else []) + [move, f"acc = (acc + {i}) % 9"]
            return [f"let {c} := 0", r.choice(heads)] + ["   " + x for x in body] + ["}"]
        if n or not inlam:
            e = self.call(env, inlam)
            if e:
                return [f"{n or 'acc'} = ({n or 'acc'} + {e}) % 9"]
        return []

    def program(self):
        r = self.r
        out = ["#mode=strict", "~ generated: closures and references", self.CLS]
        names = []
        for _ in range(r.randint(3, 5)):
            self.loc, self.refs, self.calls, self.moves = set(), [], [], []
            fn = self.nm("t")
            env = r.sample(list(self.TYPES), r.randint(4, 8))
            decl = {"I": lambda: str(r.randint(1, 6)), "S": lambda: f"\"{r.choice('pqr') * 24}\"", "L": lambda: "[" + ", ".join(str(r.randint(0, 8)) for _ in range(r.randint(2, 5))) + "]", "O": lambda: f"Box({r.randint(1, 6)})"}
            L = ["let acc := 0"]
            for v in env:
                t = self.TYPES[v]
                if t in decl:
                    L.append(f"let {v} := {decl[t]()}")
                else:
                    one = "define lambda function(x: int) -> int: { return x + 1 }"
                    L.append({"F": f"let {v}: function[(int) -> int] = {one}", "FL": f"let {v}: list[function[(int) -> int]] = [{one}]", "FD": f"let {v}: dict[str, function[(int) -> int]] = {{\"a\": {one}}}"}[t])
            shown = ", ".join(["acc"] + [v for v in env if self.TYPES[v] in "ISL" and len(self.TYPES[v]) == 1] + [f"{v}.{f}" for v in env if self.TYPES[v] == "O" for f in ("n", "s", "xs")] + [f"length({v})" for v in env if self.TYPES[v] in ("FL", "FD")])
            for _ in range(r.randint(5, 9)):
                body = self.stmt(env, 0, False)
                if not body:
                    continue
                if body[0].startswith(("let r", "let const q")):
                    L += body
                else:
                    L += ["try: {"] + ["   " + x for x in body] + ["} catch Error as e do: { println(e.message) }"]
                if r.random() < 0.6:
                    L.append(f"println({shown})")
            L.append(f"println({shown})")
            out += [f"define function {fn}() -> None: {{"] + ["   " + x for x in L] + ["}"]
            names.append(fn)
        out += ["define function main() -> None: {"] + [f"   {f}()" for f in names] + ["}"]
        return "\n".join(out) + "\n"


class GCo:
    """constructors: chains of one to three classes whose fields are set in a random order, with method calls, functions, prints, registrations and closures in between that read
    fields which may not be set yet (the VM raises AttributeError); overridden methods called by the constructor of a base class; then loops over `self.opt.w` with `not` and append."""
    INIT = {"int": lambda r: str(r.randint(0, 9)), "float": lambda r: f"{r.randint(0, 9)}.5", "str": lambda r: f"\"{r.choice('xyz') * r.choice([1, 30])}\"", "bool": lambda r: r.choice(["true", "false"]),
            "list[int]": lambda r: "[" + ", ".join(str(r.randint(0, 5)) for _ in range(r.randint(1, 5))) + "]", "dict[str, int]": lambda r: "{\"a\": " + str(r.randint(1, 9)) + "}", "Opt": lambda r: f"Opt({r.randint(0, 5)}, {r.randint(0, 4)})"}
    READ = {"int": "self.%s", "float": "int(self.%s)", "str": "length(self.%s)", "bool": "(1 if self.%s else 0)", "list[int]": "self.%s[0]", "dict[str, int]": "self.%s[\"a\"]", "Opt": "self.%s.w"}
    HEAD = """#mode=strict
~ generated: constructors
define class Opt: {
#public:
   define function __construct__(const w: int, const h: int) -> object: {
      let self.w: int = w
      let self.h: int = h
   }
#protected:
#private:
}"""

    def __init__(self, rng):
        self.r = rng

    def step(self, methods, cls, i):
        r = self.r
        m = r.choice(methods)
        try_ = lambda x: f"try: {{ {x} }} catch Error as e do: {{ println(e.__class_name__, e.message) }}"
        kind = r.randint(0, 6)
        if kind == 6:
            return [f"let me{i} := self", f"let get{i}: function[() -> int] = define lambda function<<me{i}>>() -> int: {{ return me{i}.{m}() }}", try_(f"println(get{i}())")]
        return [try_([f"println(self.{m}())", f"let const v := self.{m}() println(v + 1)", f"println(ask(self))", f"KEPT.append(self) println(KEPT[-1].{m}())", "println(self)", f"println(string(self) + \"!\")"][kind])]

    def program(self):
        r = self.r
        out = [self.HEAD]
        depth, methods, fields, bodies = r.randint(1, 3), ["m0", "m1"], [], []
        for c in range(depth):
            mine = [(f"f{c}{i}", r.choice(list(self.INIT))) for i in range(r.randint(1, 4))]
            if c == 0:
                mine.append(("opt", "Opt"))
            r.shuffle(mine)
            body = []
            early = r.random() < 0.6  # half of the programs read only what is set, those stay native
            for i, (f, t) in enumerate(mine):
                if early and r.random() < 0.5:
                    body += self.step(methods, c, len(body))
                val = self.INIT[t](r)
                done = [x for x in mine[:i] if x[1] in ("int", "str", "list[int]")]
                if t == "int" and done and r.random() < 0.5:
                    val = self.READ[done[-1][1]] % done[-1][0] + " + k"
                body.append(f"let self.{f}: {t} = {val}")
            sup = [f"super().__construct__(k + {r.randint(0, 3)})"] if c else []
            at = r.randint(0, len(body)) if early and r.random() < 0.4 else 0
            while at and body[at - 1].startswith("let me") or (0 < at < len(body) and body[at - 1].startswith("let get")):
                at -= 1
            body[at:at] = sup
            if early or c == depth - 1:
                body += self.step(methods, c, len(body))
            fields += mine
            ms = []
            for m in (methods if c == 0 else r.sample(methods, r.randint(0, 2))):
                seen = r.sample(fields, r.randint(1, min(3, len(fields))))
                expr = " + ".join(self.READ[t] % f for f, t in seen)
                ms.append(f"   define function {m}() -> int: {{ return {expr} }}")
            if c == 0 or r.random() < 0.3:
                f, t = r.choice(fields)
                ms.append(f"   define function __to_string__() -> str: {{ return \"C{c} \" + string({self.READ[t] % f}) }}")
            if c == 0:
                lst = next((f for f, t in fields if t == "list[int]"), None)
                cond = r.choice([f"not (x + y === {r.randint(0, 4)})", "not (x > y)"] + ([f"not (x < length(self.{lst}) and self.{lst}[x] === y)"] if lst else []))
                ms += ["   define function scan() -> list[int]: {", "      let out: list[int] = []", "      for const y in 0..self.opt.h do: {",
                       f"         for const x in 0..self.opt.w do: {{ if {cond}: {{ out.append(y * self.opt.w + x) }}" + (" if x === 2: { self.opt.w -= 1 }" if r.random() < 0.3 else "") + " }", "      }", "      return out", "   }"]
            out += [f"define class C{c}:" + (f" inherits C{c - 1}:" if c else "") + " {", "#public:", "   define function __construct__(const k: int) -> object: {"] + ["      " + x for x in body] + ["   }"] + ms + ["#protected:", "#private:", "}"]
        out += ["let KEPT: list[C0] = []", "define function ask(const o: C0) -> int: { return o.m0() - o.m1() }", "define function make(const k: int) -> None: {"]
        for c in range(depth):
            out += ["   try: {", f"      let o := C{c}(k)", "      println(o.m0(), o.m1(), ask(o), o)", "      println(o.scan())", "   } catch Error as e do: { println(e.__class_name__, e.message) }"]
        out += ["}", "define function main() -> None: {", "   make(1)", "   make(4)", "}"]
        return "\n".join(out) + "\n"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--count", type=int, default=100)
    ap.add_argument("--out", required=True)
    ap.add_argument("--classes", action="store_true", help="generate class programs (stage S5)")
    ap.add_argument("--errors", action="store_true", help="generate error-class / optional / enum-helper programs (stage S6)")
    ap.add_argument("--dicts", action="store_true", help="generate dict programs (stage S7)")
    ap.add_argument("--tuples", action="store_true", help="generate tuple and set programs (stage S7)")
    ap.add_argument("--s8", action="store_true", help="generate stage S8 programs: lists of tuples, lambdas, int | float, comprehensions, sets")
    ap.add_argument("--s9", action="store_true", help="generate stage S9 programs: bigint, cached, slices, imports (writes mod_s9_fz.ymm into the output folder)")
    ap.add_argument("--s10", action="store_true", help="generate stage S10 programs: variadic / keyword parameters, tuple +, set operators, list ordering, and/or operands, __to_bool__ / __lacks__")
    ap.add_argument("--s11", action="store_true", help="generate stage S11 programs: unions of scalars, __traverse__")
    ap.add_argument("--s12", action="store_true", help="generate stage S12 programs: set methods")
    ap.add_argument("--s13", action="store_true", help="generate stage S13 programs: static fields, try / finally with jumps, for over several collections, ++ as a value, is in a tuple")
    ap.add_argument("--s15", action="store_true", help="generate stage S15 programs: reference loops, throw of Warnings, @ arguments, $ of aliased lists, shadowing initialisers, evaluation order, error texts")
    ap.add_argument("--s16", action="store_true", help="generate stage S16 programs: reference aliases and element references, return @local, swap, list(range), main(args), Warnings met at run time")
    ap.add_argument("--s17", action="store_true", help="generate stage S17 programs: unions as std::variant (None inside a union, widening, narrowing, lists and dicts of unions, inferred union literals)")
    ap.add_argument("--s18", action="store_true", help="generate stage S18 programs: narrowing with `is T`, typeof, `!== None`, the `as` bindings (copy, const, @, @const) in if / elif / while, unions of classes")
    ap.add_argument("--s19", action="store_true", help="generate stage S19 programs: library calls the native backend takes boxed (Os files and Env, Time.Format / Local, Math.Arcsinh / RoundToPower)")
    ap.add_argument("--s20", action="store_true", help="generate stage S20 programs: references that can die (list / dict entries, rebinding, reference loops)")
    ap.add_argument("--s21", action="store_true", help="generate stage S21 programs: typed library calls (Math, Time.Format, Os, System, Regex) with random arguments and domain errors")
    ap.add_argument("--s22", action="store_true", help="generate stage S22 programs: float ranges, FileStream handles in a scratch folder, destructor timing with several objects")
    ap.add_argument("--s23", action="store_true", help="generate stage S23 programs: reference aliases (reseat, redeclare), @l[i] / @o.f arguments, reference loops over lists of lists / strings / objects, const references, functions returning a reference, reference errors, dead references, main with parameters")
    ap.add_argument("--s24", action="store_true", help="generate stage S24 programs: reference loops over a list the body changes, functions returning an element reference, @ arguments to plain parameters, reference errors, tuple reference loops")
    ap.add_argument("--s25", action="store_true", help="generate stage S25 programs: skip with a computed count, calls in top-level initialisers, string / tuple element assignment, is against types and objects, nested functions, caught errors against classes, return @g[i] of a global list, overflowing int comprehensions")
    ap.add_argument("--fixed", action="store_true", help="generate fixed-width number programs: int8 .. uint64, float32, float64 arithmetic with overflow edges, conversions, shifts, Rust-style methods")
    ap.add_argument("--vectors", action="store_true", help="generate LT3 programs: vectors (literals, copies, operators, methods, loops, caught errors)")
    ap.add_argument("--constructors", action="store_true", help="generate constructor programs: fields set in a random order, methods, overrides, hooks and closures that read them too early")
    ap.add_argument("--closures", action="store_true", help="generate closure programs: lambdas that replace, drop and share each other, captures and references that change loops around them")
    ap.add_argument("--share", action="store_true", help="N5 sharing mode: one container shared through a source and a sink route per program; with --ymm, compare the VM with `-t` where the strict backend says no (the kept programs are the differing ones)")
    ap.add_argument("--verbose", action="store_true")
    ap.add_argument("--keep", action="store_true", help="with --share: keep the programs whose build equals the VM in OUT/equal (the differing ones stay in OUT with a .diff)")
    ap.add_argument("--poison", action="store_true", help="with --share: every program also holds a dead stdin read, so the strict backend refuses all and the old backend builds them")
    ap.add_argument("--ymm", help="drop programs the checker refuses or the native backend does not take")
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)
    if a.s9:
        with open(os.path.join(a.out, "mod_s9_fz.ymm"), "w") as f:
            f.write(MOD_S9)
    kept = dropped = 0
    reasons = {}
    if a.share:
        GSh.poison = a.poison
        return share_main(a)
    for i in range(a.count):
        rng = random.Random(a.seed * 1000003 + i)
        src = (GCo(rng) if a.constructors else GF(rng) if a.closures else GFx(rng) if a.fixed else GVec(rng) if a.vectors else GH(rng) if a.s25 else GJ(rng) if a.s24 else GK(rng) if a.s23 else GQ(rng) if a.s22 else GL(rng) if a.s21 else GR(rng) if a.s20 else GA(rng) if a.s19 else GW(rng) if a.s18 else GV(rng) if a.s17 else GZ(rng) if a.s16 else GY(rng) if a.s15 else GX(rng) if a.s13 else GM(rng) if a.s12 else GU(rng) if a.s11 else GS(rng) if a.s10 else GB(rng) if a.s9 else GN(rng) if a.s8 else GT(rng) if a.tuples else GD(rng) if a.dicts else GE(rng) if a.errors else GC(rng) if a.classes else G(rng)).program()
        name = os.path.join(a.out, ("fco_" if a.constructors else "fcl_" if a.closures else "ffx_" if a.fixed else "fvec_" if a.vectors else "fh25_" if a.s25 else "fj24_" if a.s24 else "fk23_" if a.s23 else "fq22_" if a.s22 else "fl" if a.s21 else "fr" if a.s20 else "fa" if a.s19 else "fw" if a.s18 else "fv" if a.s17 else "fq" if a.s16 else "fy" if a.s15 else "fx" if a.s13 else "fm" if a.s12 else "fu" if a.s11 else "fs" if a.s10 else "fb" if a.s9 else "fn" if a.s8 else "ft" if a.tuples else "fd" if a.dicts else 'fe' if a.errors else 'fc' if a.classes else 'fz') + f'_{a.seed}_{i}.ymm')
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
