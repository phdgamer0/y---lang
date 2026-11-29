#!/usr/bin/env python3
"""Random y-- programs for the differential checker (VM output against `ymm --emit-cpp` output).

usage: gen.py --seed N --count M --out DIR [--order] [--dtor P] [--size S]

Every program is built from templates over: typed / const / untyped locals, `@` references, `$` copies, defaults,
named arguments, varargs, overloads, `cached`, lambdas, nested functions, classes (inheritance, magic methods,
destructors), try / catch / finally with typed catches and rethrow, comprehensions, `switch`, `for` over range /
list / dict / string / object with `__traverse__`, `delete`, multiple assignment, f-strings, BigInt growth, tuples
as dict keys, list callbacks (`map`, `select`, ...). Programs print checkpoints; the checker compares them.
The same --seed gives the same programs (program i uses seed N * 100003 + i).

Calls that change state outside their own locals ("effectful": writes to globals, `@` parameters, fields) are
normally hoisted into a statement of their own (`let v = f(x)`), so the order of evaluation inside an expression
cannot matter. --order drops that rule: effectful calls appear next to reads of the state they change. That mode
finds evaluation-order differences (docs/hunt-transpiler.md, bugs 1 to 4) in most programs, so it hides anything else.
--dtor P: share of programs with a class that has `__destruct__` (default 0.25; such programs use the Env backend).
--quiet-known: leave out the constructs behind the differences already reported (const locals and parameters, typed int
parameters, defaults that are not plain non-negative literals), so that a run shows what is left. Use with --dtor 0:
destructor order in blocks is a known difference too.
"""
import argparse, os, random

ERRS = ["ValueError", "KeyError", "IndexError", "TypeError", "RuntimeError"]
PARENT = {"KeyError": "LookupError", "IndexError": "LookupError"}


class Fn:
    def __init__(self, name, params, ret, pure, min_args=None, kw=False):
        self.name, self.params, self.ret, self.pure = name, params, ret, pure  # params: list of (name, kind, mode)
        self.min_args = len(params) if min_args is None else min_args
        self.kw = kw  # may be called with named arguments


class Gen:
    def __init__(self, seed, order=False, dtor=0.25, size=1.0, quiet=False):
        self.r = random.Random(seed)
        self.order, self.size, self.quiet = order, size, quiet
        self.use_dtor = self.r.random() < dtor
        self.n = 0
        self.scopes = [[]]          # list of blocks, each a list of (name, kind, flags)
        self.fns = []               # callable from the code being generated
        self.classes = []           # dicts: name, dunders, parent
        self.in_pure = False
        self.in_func = None         # return kind of the function being generated
        self.loop = 0
        self.depth = 0
        self.lines = []

    # ---------- helpers ----------
    def uid(self, p):
        self.n += 1
        return f"{p}{self.n}"

    def ch(self, xs):
        return self.r.choice(xs)

    def p(self, x):
        return self.r.random() < x

    def vars(self, kind, writable=False):
        out = []
        for b in self.scopes:
            for (n, k, fl) in b:
                if k == kind and not (writable and ("const" in fl or "loop" in fl)):
                    out.append((n, k, fl))
        return out

    def declare(self, name, kind, flags=()):
        self.scopes[-1].append((name, kind, tuple(flags)))

    def push(self):
        self.scopes.append([])

    def pop(self):
        self.scopes.pop()

    # ---------- expressions ----------
    def lit_int(self):
        return str(self.ch([0, 1, 2, 3, 5, 7, 10, -1, -4, 100, 4611686018427387904, 9223372036854775807]) if self.p(0.9) else self.r.randint(-50, 50))

    def small(self):
        return str(self.r.randint(1, 4))

    def e_int(self, d=0):
        r, c = self.r, []
        vs = self.vars("int")
        if d >= 3 or self.p(0.25):
            return self.ch(vs)[0] if vs and self.p(0.7) else self.lit_int()
        c += ["bin"] * 6 + ["len", "tern", "abs", "paren"]
        if vs: c += ["var"] * 4
        if self.vars("list"): c += ["idx", "lsum", "has"] * 1
        if self.vars("dict"): c += ["dget", "didx"]
        if self.vars("str"): c += ["slen", "sfind"]
        if self.vars("obj"): c += ["ofield", "oget", "ocalc", "olen", "oat", "oplus"]
        if self.vars("float"): c += ["fint"]
        fs = [f for f in self.fns if f.ret == "int" and (f.pure or self.order)]
        if fs: c += ["call"] * 5
        if self.vars("fnv"): c += ["fnv"] * 2
        if self.vars("tuple"): c += ["tup"]
        k = self.ch(c)
        if k == "var": return self.ch(vs)[0]
        if k == "bin":
            op = self.ch(["+", "+", "-", "*", "%", "//", "**", "<<"])
            a = self.e_int(d + 1)
            if op in ("%", "//"): return f"{a} {op} {self.ch(['2', '3', '7', self.e_int(d + 2)])}"
            if op == "**": return f"({a}) ** {self.ch(['2', '3'])}"
            if op == "<<": return f"({a} << {self.ch(['1', '4', '62'])})"
            return f"{a} {op} {self.e_int(d + 1)}"
        if k == "paren": return f"({self.e_int(d + 1)})"
        if k == "len": return f"length({self.e_list(d + 1)})" if self.p(0.5) else f"length({self.e_str(d + 1)})"
        if k == "tern": return f"({self.e_int(d + 1)} if {self.e_bool(d + 1)} else {self.e_int(d + 1)})"
        if k == "abs": return f"{self.ch(['abs', 'int'])}({self.e_int(d + 1)})" if self.p(0.6) else f"max({self.e_int(d + 1)}, {self.e_int(d + 1)})"
        if k == "idx": return f"{self.ch(self.vars('list'))[0]}[{self.ch(['0', '1', '-1', self.e_int(d + 2)])}]"
        if k == "lsum": return f"{self.ch(self.vars('list'))[0]}.{self.ch(['sum', 'max', 'min'])}()"
        if k == "has": return f"{self.ch(self.vars('list'))[0]}.count({self.e_int(d + 2)})"
        if k == "dget": return f"{self.ch(self.vars('dict'))[0]}.get({self.dkey()}, {self.lit_int()})"
        if k == "didx": return f"{self.ch(self.vars('dict'))[0]}[{self.dkey()}]"
        if k == "slen": return f"{self.ch(self.vars('str'))[0]}.count(\"a\")"
        if k == "sfind": return f"{self.ch(self.vars('str'))[0]}.find({self.ch(['\"a\"', '\"b\"', '\"zz\"'])})"
        if k == "fint": return f"int({self.e_float(d + 1)})"
        if k == "tup": return f"{self.ch(self.vars('tuple'))[0]}[{self.ch(['0', '1'])}]"
        if k == "fnv": return f"{self.ch(self.vars('fnv'))[0]}({self.e_int(d + 1)})"
        if k == "call": return self.call(self.ch(fs), d)
        o = self.ch(self.vars("obj"))
        cls = self.cls_of(o)
        if k == "ofield": return f"{o[0]}.n"
        if k == "oget": return f"{o[0]}.get()"
        if k == "ocalc": return f"{o[0]}.calc({self.e_int(d + 1)})"
        if k == "olen" and "__count__" in cls["dunders"]: return f"length({o[0]})"
        if k == "oat" and "__at__" in cls["dunders"]: return f"{o[0]}[{self.ch(['0', '1', '5'])}]"
        if k == "oplus" and "__plus__" in cls["dunders"]:
            o2 = self.ch([v for v in self.vars("obj") if self.cls_of(v)["dunders"] == cls["dunders"]] or [o])
            return f"({o[0]} + {o2[0]}).n"
        return f"{o[0]}.n"

    def cls_of(self, v):
        for c in self.classes:
            if ("cls:" + c["name"]) in v[2]:
                return c
        return self.classes[0]

    def dkey(self):
        return self.ch(['"a"', '"b"', '"c"', '"zz"'])

    def e_float(self, d=0):
        vs = self.vars("float")
        if d >= 2 or self.p(0.3):
            return self.ch(vs)[0] if vs and self.p(0.6) else self.ch(["0.5", "1.5", "2.0", "0.1", "1e3", "3.25"])
        k = self.ch(["div", "mul", "add", "conv"])
        if k == "div": return f"{self.e_int(d + 1)} / {self.ch(['2', '4', '3', '8'])}"
        if k == "mul": return f"{self.e_float(d + 1)} * {self.e_float(d + 1)}"
        if k == "add": return f"{self.e_float(d + 1)} + {self.e_int(d + 2)}"
        return f"float({self.e_int(d + 1)})"

    def e_bool(self, d=0):
        if d >= 3 or self.p(0.15):
            vs = self.vars("bool")
            return self.ch(vs)[0] if vs and self.p(0.5) else self.ch(["true", "false"])
        c = ["cmp"] * 5 + ["and", "or", "not", "strict", "scmp"]
        if self.vars("list"): c += ["in"]
        if self.vars("dict"): c += ["din"]
        if len(self.vars("obj")) >= 1: c += ["ocmp", "onone", "ois"]
        k = self.ch(c)
        if k == "cmp": return f"{self.e_int(d + 1)} {self.ch(['<', '>', '<=', '>=', '==', '!='])} {self.e_int(d + 1)}"
        if k == "strict": return f"{self.e_int(d + 1)} {self.ch(['===', '!=='])} {self.e_int(d + 1)}"
        if k == "scmp": return f"{self.e_str(d + 1)} {self.ch(['==', '<', '==='])} {self.e_str(d + 1)}"
        if k == "and": return f"({self.e_bool(d + 1)} & {self.e_bool(d + 1)})"
        if k == "or": return f"({self.e_bool(d + 1)} | {self.e_bool(d + 1)})"
        if k == "not": return f"(not {self.e_bool(d + 1)})"
        if k == "in": return f"{self.e_int(d + 1)} is in {self.ch(self.vars('list'))[0]}"
        if k == "din": return f"{self.dkey()} is in {self.ch(self.vars('dict'))[0]}"
        o = self.ch(self.vars("obj"))
        cls = self.cls_of(o)
        if k == "onone": return f"{o[0]} {self.ch(['===', '!=='])} None"
        if k == "ois": return f"{o[0]} is {self.ch(self.classes)['name']}"
        o2 = self.ch([v for v in self.vars("obj") if self.cls_of(v)["dunders"] == cls["dunders"]] or [o])
        if "__less__" in cls["dunders"] and self.p(0.5): return f"{o[0]} < {o2[0]}"
        if "__equals__" in cls["dunders"]: return f"{o[0]} == {o2[0]}"
        return f"{o[0]} === {o2[0]}"

    def e_str(self, d=0):
        vs = self.vars("str")
        if d >= 3 or self.p(0.25):
            return self.ch(vs)[0] if vs and self.p(0.6) else self.ch(['"a"', '"ab"', '""', '"x y"', '"é"', '"A1"'])
        c = ["cat"] * 2 + ["f"] * 3 + ["conv", "meth", "mul", "slice", "join", "tern"]
        if self.vars("obj"): c += ["ostr"]
        fs = [f for f in self.fns if f.ret == "str" and (f.pure or self.order)]
        if fs: c += ["call"] * 2
        k = self.ch(c)
        if k == "cat": return f"{self.e_str(d + 1)} + {self.e_str(d + 1)}"
        if k == "f":
            parts = []
            for _ in range(self.r.randint(1, 3)):
                kind = self.ch(["int", "str", "bool", "list", "float", "spec"])
                if kind == "int": parts.append("{" + self.e_int(d + 2) + "}")
                elif kind == "str": parts.append("{" + self.e_str(d + 2).replace('"', "'") + "}" if False else "{" + (self.ch(vs)[0] if vs else "1") + "}")
                elif kind == "bool": parts.append("{" + self.e_bool(d + 2) + "}")
                elif kind == "float": parts.append("{" + self.e_float(d + 2) + self.ch(["", ":.2f", ":8.3f"]) + "}")
                elif kind == "spec": parts.append("{" + (self.ch(self.vars("int"))[0] if self.vars("int") else "7") + self.ch([":5", ":<4", ":05", ":x", ":,"]) + "}")
                else: parts.append("{" + (self.ch(self.vars("list"))[0] if self.vars("list") else "[1]") + "}")
            return 'f"' + self.ch(["", "v=", "<"]) + self.ch([" ", ",", "|"]).join(parts) + '"'
        if k == "conv": return f"string({self.e_int(d + 1)})"
        if k == "meth": return f"({self.e_str(d + 1)}).{self.ch(['upper', 'lower', 'strip', 'capitalize'])}()"
        if k == "mul": return f"{self.e_str(d + 1)} * {self.small()}"
        if k == "slice": return f"({self.e_str(d + 1)})[{self.ch(['0:1', '1:', ':2', '0:-1'])}]"
        if k == "join": return f"[string(_q) for _q in {self.e_list(d + 1)}].join(\",\")"
        if k == "tern": return f"({self.e_str(d + 1)} if {self.e_bool(d + 1)} else {self.e_str(d + 1)})"
        if k == "call": return self.call(self.ch(fs), d)
        return f"string({self.ch(self.vars('obj'))[0]})"

    def e_list(self, d=0):
        vs = self.vars("list")
        if d >= 3 or self.p(0.25):
            return self.ch(vs)[0] if vs and self.p(0.7) else "[" + ", ".join(self.lit_int() for _ in range(self.r.randint(0, 4))) + "]"
        c = ["lit"] * 2 + ["comp"] * 2 + ["range"]
        if vs: c += ["cat", "slice", "copy", "cb", "cb", "sortd"]
        k = self.ch(c)
        if k == "lit": return "[" + ", ".join(self.e_int(d + 1) for _ in range(self.r.randint(1, 4))) + "]"
        if k == "range": return f"[_r for _r in range({self.small()})]"
        if k == "comp":
            src = self.ch(vs)[0] if vs and self.p(0.6) else f"(range({self.small()}))"
            v = self.uid("_c")
            self.push(); self.declare(v, "int", ["loop"])
            body = self.e_int(d + 1)
            cond = ""  # no filter: the VM parser takes `if c]` for a ternary when a later line has `else` (VM finding V1)
            self.pop()
            return f"[{body} for {v} in {src}{cond}]"
        v = self.ch(vs)[0]
        if k == "cat": return f"{v} + {self.e_list(d + 1)}"
        if k == "slice": return f"{v}[{self.ch(['1:', ':2', '0:-1', '::2'])}]"
        if k == "copy": return f"${v}"
        if k == "sortd": return f"({v} + []).{self.ch(['sort', 'reverse', 'unique'])}()"
        fs = [f for f in self.fns if f.ret in ("int", "bool") and len(f.params) >= 1 and f.min_args <= 1 and f.params[0][1] == "int" and f.params[0][2] in ("", "typed") and (f.pure or self.order)]
        if not fs: return v
        f = self.ch(fs)
        return f"{v}.{self.ch(['map', 'select', 'reject'])}({f.name})"

    def e_any(self, d=1):
        k = self.ch(["int", "int", "str", "bool", "list", "float"])
        return getattr(self, "e_" + k)(d)

    def call(self, f, d):
        args, named = [], f.kw and self.p(0.25)
        n = len(f.params) if self.p(0.6) else self.r.randint(f.min_args, len(f.params))
        for i, (pn, pk, mode) in enumerate(f.params[:n]):
            if i == 0 and f.name.startswith("rf"):
                args.append((pn, f"({self.e_int(d + 2)}) % 6")); continue
            if mode == "ref":
                vs = self.vars(pk, writable=True)
                vs = [v for v in vs if "typed" not in v[2] and "noref" not in v[2]]
                if not vs:
                    return self.lit_int() if f.ret == "int" else '"noref"'
                a = "@" + self.ch(vs)[0]
            elif pk == "int": a = self.e_int(d + 1)
            elif pk == "str": a = self.e_str(d + 1)
            elif pk == "list": a = self.e_list(d + 1)
            elif pk == "obj":
                vs = self.vars("obj")
                a = self.ch(vs)[0] if vs else f"{self.classes[0]['name']}(1)"
            else: a = self.e_any(d + 1)
            args.append((pn, a))
        if f.name.startswith("vf") and self.p(0.5):
            args += [("", self.e_int(d + 1)) for _ in range(self.r.randint(1, 3))]
        if named and all(m != "ref" for _, _, m in f.params[:n]) and not f.name.startswith("vf"):
            self.r.shuffle(args)
            return f"{f.name}(" + ", ".join(f"{pn} = {a}" for pn, a in args) + ")"
        return f"{f.name}(" + ", ".join(a for _, a in args) + ")"

    # ---------- statements ----------
    def emit(self, s):
        self.lines.append("   " * (self.depth + 1) + s)

    def checkpoint(self):
        items = []
        for kind in ("int", "str", "list", "dict", "bool", "float", "tuple"):
            vs = self.vars(kind)
            self.r.shuffle(vs)
            items += [v[0] for v in vs[:2]]
        for v in self.vars("obj")[:2]:
            items.append(f"{v[0]}.n")
        self.emit(f'println("cp{self.uid("")}", ' + ", ".join(items or ['"-"']) + ")")

    def block(self, n, pure=None):
        self.push(); self.depth += 1
        for _ in range(n):
            self.stmt()
        self.depth -= 1; self.pop()

    def new_let(self):
        kind = self.ch(["int"] * 5 + ["str"] * 2 + ["list"] * 3 + ["dict", "bool", "float", "obj", "obj", "tuple", "fnv", "ref"])
        if kind == "obj" and not self.classes: kind = "int"
        if kind == "int":
            name = self.uid("i")
            form = self.ch(["", "", "", "typed", "const", "infer"])
            if self.quiet and form == "const": form = ""
            e = self.e_int()
            if form == "typed": self.emit(f"let {name}: int = {e}"); self.declare(name, "int", ["typed"])
            elif form == "const": self.emit(f"let const {name} = {e}"); self.declare(name, "int", ["const"])
            elif form == "infer": self.emit(f"let {name} := {e}"); self.declare(name, "int", ["typed"])
            else: self.emit(f"let {name} = {e}"); self.declare(name, "int")
        elif kind == "str":
            name = self.uid("s"); t = self.ch(["", "", ": string"])
            self.emit(f"let {name}{t} = {self.e_str()}"); self.declare(name, "str", ["typed"] if t else [])
        elif kind == "float":
            name = self.uid("x"); t = self.ch(["", ": float"])
            self.emit(f"let {name}{t} = {self.e_float()}"); self.declare(name, "float", ["typed"] if t else [])
        elif kind == "bool":
            name = self.uid("b")
            self.emit(f"let {name} = {self.e_bool()}"); self.declare(name, "bool")
        elif kind == "list":
            name = self.uid("l")
            vs = self.vars("list")
            if vs and self.p(0.25):
                src = self.ch(vs)[0]
                self.emit(f"let {name} = {self.ch(['', '$'])}{src}")
            else:
                self.emit(f"let {name} = {self.e_list()}")
            self.declare(name, "list")
        elif kind == "dict":
            name = self.uid("d")
            self.emit(f'let {name} = {{"a": {self.e_int(1)}, "b": {self.e_int(1)}}}'); self.declare(name, "dict")
        elif kind == "tuple":
            name = self.uid("t")
            self.emit(f"let {name} = ({self.e_int(1)}, {self.e_int(1)})"); self.declare(name, "tuple", ["const"])
        elif kind == "fnv":
            name = self.uid("fv")
            fs = [f for f in self.fns if f.ret == "int" and f.pure and f.min_args <= 1 and len(f.params) >= 1 and f.params[0][1] == "int" and f.params[0][2] != "ref"]
            if fs and self.p(0.5):
                self.emit(f"let {name} = {self.ch(fs).name}")
            else:
                saved = self.scopes; self.scopes = [[("q", "int", ())]]
                body = self.e_int(1)
                self.scopes = saved
                self.emit(f"let {name} = define lambda function(q): {{ return {body} }}")
            self.declare(name, "fnv", ["const"])
        elif kind == "ref":
            vs = [v for v in self.vars("int", writable=True) if "typed" not in v[2]]
            if not vs: return self.new_let()
            name = self.uid("r")
            self.emit(f"let {name} = @{self.ch(vs)[0]}"); self.declare(name, "int", ["noref"])
        else:
            c = self.ch(self.classes)
            name = self.uid("o")
            self.emit(f"let {name} = {c['name']}({self.e_int(1)})"); self.declare(name, "obj", ["cls:" + c["name"]])

    def effect_call(self):
        """a statement that is one effectful call (or a pure one), in the forms the no-unwind path rewrites"""
        fs = [f for f in self.fns if f.ret == "int" and (not self.in_pure or f.pure)]
        if not fs:
            return self.new_let()
        f = self.ch(fs)
        c = self.call(f, 1)
        form = self.ch(["let", "let", "expr", "assign", "compound", "ret"])
        ws = [v for v in self.vars("int", writable=True)]
        if form == "let" or (form in ("assign", "compound") and not ws):
            name = self.uid("i")
            self.emit(f"let {name} = {c}"); self.declare(name, "int")
        elif form == "expr": self.emit(c)
        elif form == "assign": self.emit(f"{self.ch(ws)[0]} = {c}")
        elif form == "compound": self.emit(f"{self.ch(ws)[0]} {self.ch(['+=', '-=', '*='])} {c}")
        elif self.in_func == "int" and self.p(0.3): self.emit(f"return {c}")
        else: self.emit(c)

    def stmt(self):
        r = self.r
        c = ["let"] * 6 + ["assign"] * 5 + ["cp"] * 2 + ["call"] * 4
        if self.depth < 3:
            c += ["if"] * 3 + ["for"] * 2 + ["while", "try", "try", "try", "switch", "forin", "forin", "multi"]
        if self.vars("list", True): c += ["lop"] * 3
        if self.vars("dict", True): c += ["dop"] * 2
        if self.vars("obj") and not self.in_pure: c += ["oop"] * 3
        if self.loop and self.p(0.3): c += ["brk"]
        if self.in_func and self.depth >= 1: c += ["ret", "throw"]
        if not self.in_pure and self.depth == 0 and not self.in_func: c += ["nested", "del"]
        k = self.ch(c)
        if k == "let": return self.new_let()
        if k == "cp": return self.checkpoint() if not self.in_pure else self.new_let()
        if k == "call": return self.effect_call()
        if k == "assign":
            kind = self.ch(["int"] * 4 + ["str", "list", "float", "bool"])
            ws = self.vars(kind, writable=True)
            if not ws: return self.new_let()
            v = self.ch(ws)
            if kind == "int":
                op = self.ch(["=", "=", "+=", "-=", "*=", "++", "--", "//=", "%="])
                if op in ("++", "--"): self.emit(f"{v[0]}{op}")
                elif op in ("//=", "%="): self.emit(f"{v[0]} {op} {self.ch(['2', '3', '5'])}")
                else: self.emit(f"{v[0]} {op} {self.e_int(1)}")
            elif kind == "str": self.emit(f"{v[0]} {self.ch(['=', '+='])} {self.e_str(1)}")
            elif kind == "list": self.emit(f"{v[0]} {self.ch(['=', '+='])} {self.e_list(1)}")
            elif kind == "float": self.emit(f"{v[0]} {self.ch(['=', '+=', '*='])} {self.e_float(1)}")
            else: self.emit(f"{v[0]} = {self.e_bool(1)}")
            return
        if k == "multi":
            ws = [v for v in self.vars("int", writable=True) if "typed" not in v[2]]
            if len(ws) < 2:
                a, b = self.uid("i"), self.uid("i")
                self.emit(f"let {a}, {b} = {self.e_int(1)}, {self.e_int(1)}")
                self.declare(a, "int"); self.declare(b, "int")
            else:
                a, b = r.sample(ws, 2)
                self.emit(f"{a[0]}, {b[0]} = {self.ch([b[0] + ', ' + a[0], self.e_int(1) + ', ' + self.e_int(1)])}")
            return
        if k == "lop":
            v = self.ch(self.vars("list", True))[0]
            op = self.ch(["append", "append", "set", "cset", "pop", "insert", "extend", "sort", "del"])
            if op == "append": self.emit(f"{v}.append({self.e_int(1)})")
            elif op == "set": self.emit(f"{v}[{self.ch(['0', '-1', '1', self.e_int(2)])}] = {self.e_int(1)}")
            elif op == "cset": self.emit(f"{v}[{self.ch(['0', '-1', '1'])}] {self.ch(['+=', '*=', '-='])} {self.e_int(1)}")
            elif op == "pop": self.emit(f"{v}.pop()")
            elif op == "insert": self.emit(f"{v}.insert(0, {self.e_int(1)})")
            elif op == "extend": self.emit(f"{v}.extend({self.e_list(1)})")
            elif op == "sort": self.emit(f"{v}.{self.ch(['sort', 'reverse'])}()")
            else: self.emit(f"delete {v}[0]")
            return
        if k == "dop":
            v = self.ch(self.vars("dict", True))[0]
            op = self.ch(["set", "set", "cset", "del", "tkey"])
            if op == "set": self.emit(f"{v}[{self.dkey()}] = {self.e_int(1)}")
            elif op == "cset": self.emit(f"{v}[{self.ch(['\"a\"', '\"b\"'])}] {self.ch(['+=', '*='])} {self.e_int(1)}")
            elif op == "del": self.emit(f"delete {v}[{self.dkey()}]")
            else: self.emit(f"{v}[({self.small()}, {self.small()})] = {self.e_int(1)}")
            return
        if k == "oop":
            o = self.ch(self.vars("obj"))
            op = self.ch(["add", "add", "field", "cfield", "items"])
            if op == "add":
                name = self.uid("i")
                self.emit(f"let {name} = {o[0]}.add({self.e_int(1)})"); self.declare(name, "int")
            elif op == "field": self.emit(f"{o[0]}.n = {self.e_int(1)}")
            elif op == "cfield": self.emit(f"{o[0]}.n {self.ch(['+=', '-=', '*='])} {self.e_int(1)}")
            else: self.emit(f"{o[0]}.items.append({self.e_int(1)})")
            return
        if k == "brk":
            self.emit(f"if {self.e_bool(1)}: {{ {self.ch(['break', 'continue'])} }}")
            return
        if k == "ret":
            self.emit(f"if {self.e_bool(1)}: {{ return {self.ret_expr()} }}")
            return
        if k == "throw":
            self.emit(f'if {self.e_bool(1)}: {{ throw {self.ch(ERRS)}, {self.ch([chr(34) + "boom" + chr(34), self.e_str(2)])} }}')
            return
        if k == "if":
            self.emit(f"if {self.e_bool()}: {{")
            self.block(r.randint(1, 3))
            if self.p(0.5):
                self.emit("} else: {")
                self.block(r.randint(1, 2))
            self.emit("}")
            return
        if k == "for":
            v = self.uid("k")
            hdr = self.ch([f"range({self.small()})", f"range({self.small()}, {self.e_int(2)} % 5)", f"range(4, 0, -{self.small()})"])
            self.emit(f"for {v} in {hdr} do: {{")
            self.push(); self.declare(v, "int", ["loop"]); self.loop += 1
            self.block(r.randint(1, 3))
            self.loop -= 1; self.pop()
            self.emit("}")
            return
        if k == "forin":
            c2 = ["list", "str", "dict", "tuple"]
            if any("__traverse__" in self.cls_of(v)["dunders"] for v in self.vars("obj")): c2 += ["obj"] * 2
            what = self.ch(c2)
            v = self.uid("e")
            self.push()
            if what == "list": self.emit(f"for {v} in {self.e_list(1)} do: {{"); self.declare(v, "int", ["loop"])
            elif what == "str": self.emit(f"for {v} in {self.e_str(1)} do: {{"); self.declare(v, "str", ["loop"])
            elif what == "tuple": self.emit(f"for {v} in ({self.e_int(1)}, {self.e_int(1)}) do: {{"); self.declare(v, "int", ["loop"])
            elif what == "dict":
                ds = self.vars("dict")
                src = self.ch(ds)[0] if ds else '{"a": 1, "b": 2}'
                if self.p(0.5):
                    v2 = self.uid("e")
                    self.emit(f"for {v}, {v2} in {src} do: {{"); self.declare(v2, "int", ["loop"])
                else:
                    self.emit(f"for {v} in {src} do: {{")
                self.declare(v, "any", ["loop"])
            else:
                o = self.ch([x for x in self.vars("obj") if "__traverse__" in self.cls_of(x)["dunders"]])
                self.emit(f"for {v} in {o[0]} do: {{"); self.declare(v, "int", ["loop"])
            self.loop += 1
            self.block(r.randint(1, 3))
            self.loop -= 1; self.pop()
            self.emit("}")
            return
        if k == "while":
            w = self.uid("w")
            self.emit(f"let {w} = 0")
            self.emit(f"while {w} < {self.small()} do: {{")
            self.depth += 1; self.emit(f"{w} += 1"); self.depth -= 1
            self.loop += 1
            self.block(r.randint(1, 3))
            self.loop -= 1
            self.emit("}")
            return
        if k == "switch":
            self.emit(f"switch {self.e_int(1)} % 3: {{")
            saved, self.loop = self.loop, 0
            for i in range(2):
                self.emit(f"   case {i} then do: {{")
                self.depth += 1; self.block(r.randint(1, 2)); self.emit("break"); self.depth -= 1
                self.emit("   }")
            self.emit("   default do: {")
            self.depth += 1; self.block(1); self.emit("break"); self.depth -= 1
            self.emit("   }")
            self.loop = saved
            self.emit("}")
            return
        if k == "try":
            self.emit("try: {")
            self.block(r.randint(1, 4))
            types = r.sample(ERRS + ["LookupError", "Error", "Error"], r.randint(1, 3))
            if "Error" in types:  # the catch-all last
                types = [t for t in types if t != "Error"] + ["Error"]
            types = [t for i, t in enumerate(types) if not (t in PARENT and PARENT[t] in types[:i])]
            for i, t in enumerate(types):
                e = self.uid("err")
                last = i == len(types) - 1
                self.emit(f"}} catch {t} as {e} {'do' if last else 'then do'}: {{")
                self.push(); self.depth += 1
                if not self.in_pure:
                    self.emit(f'println("caught {t}", {e}.message, {e} is {self.ch(ERRS + ["Error", "LookupError"])})')
                else:
                    n = self.uid("s"); self.emit(f"let {n} = {e}.message"); self.declare(n, "str")
                if self.p(0.5): self.stmt()
                if self.p(0.12): self.emit(self.ch([f"throw {e}", 'throw RuntimeError, "again"']))
                self.depth -= 1; self.pop()
            if self.p(0.3):
                self.emit("} else do: {"); self.block(1)
            if self.p(0.5):
                self.emit("} finally do: {")
                self.block(r.randint(1, 2))
            self.emit("}")
            return
        if k == "nested":
            name = self.uid("nf")
            saved, sd, sf, sl = self.scopes, self.depth, self.in_func, self.loop
            self.scopes, self.in_func, self.loop = [[("q", "int", ())]], "int", 0
            self.emit(f"define function {name}(q): {{")
            self.in_pure = True
            self.block(r.randint(1, 3))
            self.depth += 1; self.push(); self.declare("q", "int"); self.emit(f"return {self.e_int(1)}"); self.pop(); self.depth -= 1
            self.in_pure = False
            self.emit("}")
            self.scopes, self.depth, self.in_func, self.loop = saved, sd, sf, sl
            self.declare(name, "fnv", ["const"])
            return
        if k == "del":
            vs = [v for v in self.scopes[-1] if v[1] in ("int", "str", "list") and not v[2]]
            if len(self.scopes) != 1 or not vs or not self.use_dtor:
                return self.new_let()
            v = self.ch(vs)
            self.emit(f"delete {v[0]}")
            self.scopes[-1].remove(v)
            return

    def ret_expr(self):
        return {"int": self.e_int, "str": self.e_str, "bool": self.e_bool, "list": self.e_list}[self.in_func](1)

    # ---------- declarations ----------
    def function(self, pure):
        r = self.r
        kind = self.ch(["plain"] * 4 + ["vf", "cached", "rec", "ov", "listp", "strf", "boolf"])
        if not pure and kind in ("cached", "ov"): kind = "plain"
        name = self.uid({"vf": "vf", "cached": "cf", "rec": "rf"}.get(kind, "pf" if pure else "ef"))
        ret = {"strf": "str", "boolf": "bool"}.get(kind, "int")
        params, sig, min_args = [], [], 0
        if kind == "ov":
            for t, body in (("x: int", "return x + 1"), ("x: string", "return length(x)"), ("x", "return -1")):
                self.lines.append(f"define function {name}({t}): {{ {body} }}")
            self.fns.append(Fn(name, [("x", self.ch(["int", "str", "any"]), "")], "int", True))
            return
        np_ = r.randint(1, 3)
        seen_default = False
        for i in range(np_):
            pn = "abc"[i]
            mode = self.ch(["", "", "", "typed", "default", "ref", "const", "copy"])
            pk = "int"
            if kind == "listp" and i == 0: pk, mode = "list", self.ch(["", "", "copy", "ref"])
            if kind in ("rec", "cached") and i == 0: mode = ""
            if mode == "ref" and (pure or kind == "cached"): mode = ""
            if self.quiet and mode in ("const", "typed"): mode = ""
            if seen_default and mode not in ("default",): mode = "default"
            if mode == "typed": sig.append(f"{pn}: int"); min_args += 1
            elif mode == "default": sig.append(f"{pn} = {self.ch(['0', '1', '7', '100']) if self.quiet else self.lit_int()}"); seen_default = True
            elif mode == "ref": sig.append(f"@{pn}"); min_args += 1
            elif mode == "const": sig.append(f"const {pn}"); min_args += 1
            elif mode == "copy": sig.append(f"${pn}"); min_args += 1
            else: sig.append(pn); min_args += 1
            params.append((pn, pk, mode))
        if kind == "vf": sig.append("*rest")
        rt = " -> int" if ret == "int" and r.random() < 0.15 and kind != "rec" else ""
        self.lines.append(f"define {'cached ' if kind == 'cached' else ''}function {name}({', '.join(sig)}){rt}: {{")
        saved = self.scopes
        self.scopes = [[]]
        if not pure:
            self.scopes[0] += [("GI", "int", ()), ("GL", "list", ()), ("GD", "dict", ())]
        for pn, pk, mode in params:
            fl = []
            if mode == "const": fl.append("const")
            if mode == "typed": fl.append("typed")
            if mode == "ref": fl.append("noref")
            self.declare(pn, pk, fl)
        if kind == "vf": self.declare("rest", "tuple_", ["const"])
        self.in_pure, self.in_func, self.depth, self.loop = pure, ret, 0, 0
        callable_before = list(self.fns)
        if kind == "rec":
            self.emit(f"if a <= 0: {{ {self.ch(['return ' + self.lit_int(), 'throw ValueError, ' + chr(34) + 'bottom' + chr(34), 'return b' if np_ > 1 and params[1][1] == 'int' else 'return 1'])} }}")
            rest_args = "".join(", " + p[0] for p in params[1:] if p[2] not in ("ref",)) if all(p[2] != "ref" for p in params[1:]) else None
            rc = f"{name}(a - 1{rest_args})" if rest_args is not None else f"{name}(a - 1, " + ", ".join(("@" + p[0]) if p[2] == "ref" else p[0] for p in params[1:]) + ")"
            if self.p(0.4):
                self.emit(f"try: {{ let v = {rc} return v + {self.e_int(1)} }} catch {self.ch(ERRS)} as e do: {{ return a }}{self.ch(['', ' finally do: { GI += 1 }' if not pure else ''])}")
            else:
                for _ in range(r.randint(0, 2)): self.stmt()
                self.emit(f"return {rc} + {self.e_int(1)}")
        else:
            for _ in range(max(1, int(r.randint(1, 5) * self.size))):
                self.stmt()
            if kind == "vf": self.emit(f"return a + length(rest){self.ch(['', ' + rest[0] if length(rest) > 0 else a'])}") if False else self.emit("return a + length(rest)")
            else: self.emit(f"return {self.ret_expr()}")
        self.lines.append("}")
        self.fns = callable_before
        self.scopes, self.in_pure, self.in_func = saved, False, None
        self.fns.append(Fn(name, params, ret, pure, min_args, kw=kind in ("plain", "strf", "boolf")))

    def klass(self):
        r = self.r
        name = self.uid("C")
        parent = self.ch(self.classes) if self.classes and self.p(0.4) else None
        dunders = set(d for d in ["__plus__", "__less__", "__equals__", "__to_string__", "__count__", "__at__", "__traverse__", "__to_bool__", "__copy__"] if self.p(0.35))
        if parent: dunders |= parent["dunders"]
        L = self.lines
        L.append(f"define class {name}:{' inherits ' + parent['name'] + ':' if parent else ''} {{")
        L.append("   #public:")
        if parent and self.p(0.7):
            L.append(f"      define function __construct__(n): {{ super().__construct__(n + {self.small()}) let self.extra = n }}")
        elif not parent or True:
            f = self.ch(["let self.n = n", "let self.n: int = n", "let self.n := n"]) if not self.quiet else "let self.n = n"
            cond = self.ch(["", "", "\n         if n > 3: { let self.big = true }\n        "])
            L.append(f"      define function __construct__(n{self.ch(['', ' = 4', ': int']) if not self.quiet else ''}): {{ {f} let self.items = [n]{cond} {self.ch(['', 'let const self.k = 7'])} }}")
        saved_scopes, saved_fns = self.scopes, self.fns
        self.fns = [f for f in self.fns if f.pure]
        self.scopes = [[("x", "int", ())]]
        self.in_pure = True
        L.append(f"      define function get(): {{ return self.n{self.ch(['', ' + length(self.items)', ' * 2'])} }}")
        L.append(f"      define function calc(x): {{ return self.n + {self.e_int(1)} }}")
        self.in_pure = False
        L.append(f"      define function add(x): {{ self.items.append(x) self.n {self.ch(['+=', '-=', '='])} x {self.ch(['', 'GI += 1', '\n         if x > 50: { throw ValueError, ' + chr(34) + 'too big' + chr(34) + ' }\n        '])} return self.n }}")
        own = dunders - (parent["dunders"] if parent else set())
        if "__plus__" in own: L.append(f"      define function __plus__(o): {{ return {name}(self.n + o.n) }}")
        if "__less__" in own: L.append("      define function __less__(o): { return self.n < o.n }")
        if "__equals__" in own: L.append("      define function __equals__(o): { return self.n == o.n }")
        if "__to_string__" in own: L.append(f'      define function __to_string__(): {{ return f"{name}<{{self.n}}>" }}')
        if "__count__" in own: L.append("      define function __count__(): { return length(self.items) }")
        if "__at__" in own: L.append("      define function __at__(i): { return self.items[i] }")
        if "__to_bool__" in own: L.append("      define function __to_bool__(): { return self.n > 0 }")
        if "__copy__" in own: L.append(f"      define function __copy__(): {{ return {name}(self.n + 1000) }}")
        if "__traverse__" in own:
            L.append("      define function __traverse__(): { return ItStep(length(self.items) + 1) }")
        if self.use_dtor and self.p(0.7):
            L.append(f'      define function __destruct__(): {{ println("~{name}", self.n) }}')
        L.append("   #private:")
        L.append("   #protected:")
        L.append("}")
        self.scopes, self.fns = saved_scopes, saved_fns
        self.classes.append({"name": name, "dunders": dunders, "parent": parent})

    def program(self):
        r = self.r
        L = self.lines
        L.append("let GI = " + self.lit_int())
        L.append("let GL = [3, 1, 2]")
        L.append('let GD = {"a": 1, "b": 2}')
        L += ["define class ItStep: {", "   #public:", "      define function __construct__(n): { let self.n = n }",
              '      define function __advance__(i): { if i >= self.n: { throw IteratorError, "done" } return i * 3 }', "   #private:", "   #protected:", "}"]
        for _ in range(r.randint(1, 3)):
            self.function(pure=True)
        for _ in range(r.randint(0, 2)):
            self.klass()
        for _ in range(r.randint(2, 5)):
            self.function(pure=self.p(0.5))
        L.append("define function main(): {")
        self.scopes = [[]]
        self.in_pure, self.in_func, self.depth, self.loop = False, None, 0, 0
        for seg in range(max(2, int(r.randint(4, 9) * self.size))):
            if self.p(0.9):
                self.emit("try: {")
                self.depth += 1
                for _ in range(r.randint(1, 4)): self.stmt()
                self.depth -= 1
                e = self.uid("err")
                self.emit(f'}} catch Error as {e} do: {{ println("E", {e}.message) }}')
                # declarations made inside the try block are scoped to it
                self.scopes[-1] = [v for v in self.scopes[-1] if v[0] in self.kept]
            else:
                self.stmt()
            self.kept = {v[0] for v in self.scopes[-1]}
            self.checkpoint()
        self.emit('println("end", GI, GL, GD)')
        L.append("}")
        return "\n".join(L) + "\n"

    kept = set()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--count", type=int, default=100)
    ap.add_argument("--out", required=True)
    ap.add_argument("--order", action="store_true")
    ap.add_argument("--dtor", type=float, default=0.25)
    ap.add_argument("--size", type=float, default=1.0)
    ap.add_argument("--quiet-known", action="store_true")
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)
    for i in range(a.count):
        g = Gen(a.seed * 100003 + i, a.order, a.dtor, a.size, a.quiet_known)
        text = g.program()
        with open(os.path.join(a.out, f"g{a.seed}_{i:05d}.ymm"), "w", encoding="utf-8") as f:
            f.write(f"~ gen.py --seed {a.seed} program {i}{' --order' if a.order else ''}\n" + text)
    print(a.count, "programs in", a.out)


if __name__ == "__main__":
    main()
