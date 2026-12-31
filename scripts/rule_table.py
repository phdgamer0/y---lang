#!/usr/bin/env python3
"""The rule table: every language rule in every place it can apply, on the VM and in native code, dynamic and strict.

usage: rule_table.py [--ymm build/release/ymm] [-j N] [--rule NAME]... [--vm-only] [--md docs/rule-table.md] [--show ID]

A cell is one small program part. What it must do is written down here, from the rule, and never taken from a run:
a bug that the VM and the native code share is still found. Four modes: dynamic and strict, each on the VM and native.
A strict cell that must raise an error may also be refused by the checker. Every place has a control cell that must work,
so a template that is refused for some other reason cannot pass as "raises an error".
KNOWN lists open failures (exit status 1 only for a new one, or for a listed one that passes now: take it out).
To add a rule: a function that yields Cell(...), named in RULES. To add a place: one more line in its dict.
"""
import argparse, collections, concurrent.futures as cf, os, re, subprocess, sys, tempfile, threading

HERE = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(HERE, "scripts"))
import transpile_check as tc  # its -O0 build with a precompiled header, cached by the emitted C++
MODES = ["dyn vm", "dyn native", "strict vm", "strict native"]
KNOWN = {}  # "mode|cell name": why it is open

# error: the class(es) that must be raised, None: `expect` is printed. `#` in the texts becomes the cell's own suffix.
Cell = collections.namedtuple("Cell", "rule place case decl body expect error modes")


def cell(rule, place, case, decl, body, expect=None, error=None, modes="DS"):
    return Cell(rule, place, case, decl, body, expect, error, modes)


# ---------------------------------------------------------------- rule: what is stored fits the declared type
# place: (declarations, body, the expression read afterwards, modes). T the declared type, I the first value, V the stored one
STORE = {
    "variable": ("", "let x: T = I\nx = V", "x", "DS"),
    "global": ("let g#: T = I", "g# = V", "g#", "DS"),
    "if branch": ("", "let x: T = I\nif length(\"a\") === 1: { x = V }", "x", "DS"),
    "loop": ("", "let x: T = I\nfor const i in 0..2 do: { x = V }", "x", "DS"),
    "second name of a let": ("", "let w: T, x: T = I, I\nx = V", "x", "DS"),
    "multi assignment": ("", "let w: T, x: T = I, I\nw, x = V, V", "x", "DS"),
    "@ parameter": ("define function st#(@p): { p = V }", "let x: T = I\nst#(@x)", "x", "D"),
    "typed @ parameter": ("define function st#(@p: T) -> None: { p = V }", "let x: T = I\nst#(@x)", "x", "DS"),
    "@ passed on": ("define function st#(@p): { p = V }\ndefine function on#(@p): { st#(@p) }", "let x: T = I\non#(@x)", "x", "D"),
    "typed @ passed on": ("define function st#(@p: T) -> None: { p = V }\ndefine function on#(@p: T) -> None: { st#(@p) }", "let x: T = I\non#(@x)", "x", "DS"),
    "@ of a global": ("let g#: T = I\ndefine function st#(@p): { p = V }", "st#(@g#)", "g#", "D"),
    "@ in a method": ("define class M#: {\n#public:\ndefine function st(@p): { p = V }\n#protected:\n#private:\n}", "let x: T = I\nlet m = M#()\nm.st(@x)", "x", "D"),
    "@ of a field": ("define class H#: {\n#public:\ndefine function __construct__() -> object: { let self.f: T = I }\n#protected:\n#private:\n}\ndefine function st#(@p): { p = V }", "let h = H#()\nst#(@h.f)", "h.f", "D"),
    "@ of an element": ("define function st#(@p): { p = V }", "let xs: list[T] = [I]\nst#(@xs[0])", "xs[0]", "D"),
    "@ of a dict value": ("define function st#(@p): { p = V }", "let d: dict[str, T] = {\"k\": I}\nst#(@d[\"k\"])", "d[\"k\"]", "D"),
    "reference variable": ("", "let x: T = I\nlet r = @x\nr = V", "x", "D"),
    "for @ over a list": ("", "let xs: list[T] = [I]\nfor @v in xs do: { v = V }", "xs[0]", "D"),
    "closure <<@x>>": ("", "let x: T = I\nlet c := define lambda function<<@x>>() -> None: { x = V }\nc()", "x", "DS"),
    "field": ("define class H#: {\n#public:\ndefine function __construct__() -> object: { let self.f: T = I }\n#protected:\n#private:\n}", "let h := H#()\nh.f = V", "h.f", "DS"),
    "field in a method": ("define class H#: {\n#public:\ndefine function __construct__() -> object: { let self.f: T = I }\ndefine function st() -> None: { self.f = V }\n#protected:\n#private:\n}", "let h := H#()\nh.st()", "h.f", "DS"),
    "inherited field": ("define class P#: {\n#public:\ndefine function __construct__() -> object: { let self.f: T = I }\n#protected:\n#private:\n}\ndefine class H#: inherits P#: {\n#public:\ndefine function __construct__() -> object: { super().__construct__() }\n#protected:\n#private:\n}", "let h := H#()\nh.f = V", "h.f", "DS"),
    "constructor argument": ("define class H#: {\n#public:\ndefine function __construct__(p: T) -> object: { let self.f: T = p }\n#protected:\n#private:\n}", "let h := H#(V)", "h.f", "DS"),
    "element": ("", "let xs: list[T] = [I]\nxs[0] = V", "xs[0]", "DS"),
    "append": ("", "let xs: list[T] = [I]\nxs.append(V)", "xs[1]", "DS"),
    "insert": ("", "let xs: list[T] = [I]\nxs.insert(0, V)", "xs[0]", "DS"),
    "list literal": ("", "let xs: list[T] = [I, V]", "xs[1]", "DS"),
    "comprehension": ("", "let xs: list[T] = [V for i in 0..1]", "xs[0]", "DS"),
    "inner list": ("", "let xs: list[list[T]] = [[I]]\nxs[0][0] = V", "xs[0][0]", "DS"),
    "dict value": ("", "let d: dict[str, T] = {\"k\": I}\nd[\"k\"] = V", "d[\"k\"]", "DS"),
    "new dict key": ("", "let d: dict[str, T] = {\"k\": I}\nd[\"n\"] = V", "d[\"n\"]", "DS"),
    "argument": ("define function f#(const p: T) -> T: { return p }", "let x: T = f#(V)", "x", "DS"),
    "keyword argument": ("define function f#(const p: T) -> T: { return p }", "let x: T = f#(%p = V)", "x", "DS"),
    "default value": ("define function f#(const p: T = V) -> T: { return p }", "let x: T = f#()", "x", "DS"),
    "parameter in the body": ("define function f#(p: T) -> T: { p = V  return p }", "let x: T = f#(I)", "x", "DS"),
    "parameter, untyped result": ("define function f#(p: T): { p = V  return p }", "let x = f#(I)", "x", "D"),
    "method parameter": ("define class P#: {\n#public:\ndefine function f(p: T): { p = V  return p }\n#protected:\n#private:\n}", "let m = P#()\nlet x = m.f(I)", "x", "D"),
    "lambda parameter": ("", "let f := define lambda function(p: T): { p = V  return p }\nlet x = f(I)", "x", "D"),
    "return value": ("define function f#() -> T: { return V }", "let x: T = f#()", "x", "DS"),
    "ternary": ("", "let x: T = I\nx = V if length(\"a\") === 1 else I", "x", "DS"),
    "lambda result": ("", "let f := define lambda function() -> T: { return V }\nlet x: T = f()", "x", "DS"),
}
# (T, I, V, printed or None = TypeError). The first line of every type is the control cell
STORE_CASES = [
    ("int", "1", "2", "2"), ("int", "1", '"s"', None), ("int", "1", "2.5", None),
    ("float", "1.5", "2.5", "2.5"), ("float", "1.5", "3", "3.0"), ("float", "1.5", '"s"', None),
    ("str", '"a"', '"b"', "b"), ("str", '"a"', "1", None),
    ("bool", "true", "false", "false"), ("bool", "true", "1", None),
    ("int | str", "1", '"s"', "s"), ("int | str", "1", "2.5", None),
    ("int | None", "1", "None", "None"), ("int | None", "1", '"s"', None),
    ("int | float", "1.5", "3", "3"), ("int | float", "1", '"s"', None),
    ("list[int]", "[1]", "[2]", "[2]"), ("list[int]", "[1]", '["s"]', None),
]


# a scalar return type is a cast (book 8.7.4): these raise nothing in a dynamic file; the strict checker refuses them
RETURN_CAST = {("str", "1"): "1", ("bool", "1"): "true"}


def rule_store():
    for (T, I, V, want) in STORE_CASES:
        for place, (decl, body, read, modes) in STORE.items():
            fill = lambda s: re.sub(r"\b[TIV]\b", lambda m: {"T": T, "I": I, "V": V}[m[0]], s)
            text = fill(decl), fill(body) + "\nout(" + read + ")"
            if place in ("return value", "lambda result") and (T, V) in RETURN_CAST:
                yield cell("declared type", place, f"{T} = {V} (cast)", *text, RETURN_CAST[T, V], None, "D")
                modes = "S"
            if "None" in T and V == "None" and ("typed @" in place or "closure" in place):
                modes = modes.replace("S", "")  # S0035: the strict checker does not follow a store into a narrowed variable that is also taken by `@`
            yield cell("declared type", place, f"{T} = {V}", *text, want, None if want else ("TypeError",), modes)


# ---------------------------------------------------------------- rule: a const object stays const wherever it goes
BOX = """define class Box: {
#public:
define function __construct__(n: int) -> object: { let self.n: int = n }
define function set(v: int) -> None: { self.n = v }
#protected:
#private:
}
define class Hold: {
#public:
define function __construct__(b: Box) -> object: { let self.b: Box = b }
#protected:
#private:
}
"""
# how the const object `a` gets to the name / place Y (body, the place it is changed through)
CONST = {
    "itself": ("", "a", "DS"),
    "let": ("let b: Box = a", "b", "DS"),
    ":=": ("let b := a", "b", "DS"),
    "assignment": ("let b: Box = Box(0)\nb = a", "b", "DS"),
    "second name of a let": ("let w, b := 1, a", "b", "DS"),
    "multi assignment": ("let w: Box, b: Box = Box(0), Box(0)\nw, b = Box(1), a", "b", "DS"),
    "let of a let": ("let b := a\nlet c := b", "c", "DS"),
    "assignment in a loop": ("let b: Box = Box(0)\nfor const i in 0..2 do: { b = a }", "b", "DS"),
    "ternary": ("let b: Box = a if length(\"a\") === 1 else Box(0)", "b", "DS"),
    "list literal": ("let xs: list[Box] = [a]", "xs[0]", "DS"),
    "append": ("let xs: list[Box] = []\nxs.append(a)", "xs[0]", "DS"),
    "insert": ("let xs: list[Box] = []\nxs.insert(0, a)", "xs[0]", "DS"),
    "element store": ("let xs: list[Box] = [Box(0)]\nxs[0] = a", "xs[0]", "DS"),
    "element read back": ("let xs: list[Box] = [a]\nlet b := xs[0]", "b", "DS"),
    "list repeated": ("let xs: list[Box] = [a] * 2", "xs[1]", "DS"),
    "lists joined": ("let xs: list[Box] = [Box(0)] + [a]", "xs[1]", "DS"),
    "extend": ("let xs: list[Box] = []\nxs.extend([a])", "xs[0]", "DS"),
    "slice": ("let xs: list[Box] = [a, a]\nlet ys: list[Box] = xs[0:1]", "ys[0]", "DS"),
    "comprehension": ("let xs: list[Box] = [a for i in 0..1]", "xs[0]", "DS"),
    "pop": ("let xs: list[Box] = [a]\nlet b := xs.pop()", "b", "DS"),
    "dict value": ("let d: dict[str, Box] = {\"k\": a}", "d[\"k\"]", "DS"),
    "dict store": ("let d: dict[str, Box] = {}\nd[\"k\"] = a", "d[\"k\"]", "DS"),
    "tuple": ("let t: tuple[int, Box] = (1, a)", "t[1]", "DS"),
    "unpacked tuple": ("let t: tuple[int, Box] = (1, a)\nlet w, b = t", "b", "DS"),
    "unpacked list": ("let xs: list[Box] = [a, a]\nlet w, b = xs", "b", "DS"),
    "constructor argument": ("let h := Hold(a)", "h.b", "DS"),
    "field store": ("let h := Hold(Box(0))\nh.b = a", "h.b", "DS"),
    "field read back": ("let h := Hold(a)\nlet b := h.b", "b", "DS"),
    "function result": ("let b := give(a)", "b", "DS"),
    "copy of a list": ("let xs: list[Box] = [a]\nlet ys: list[Box] = xs", "ys[0]", "DS"),
}
# places where the change runs in a construct of its own: the whole body
CONST_BODY = {
    "loop variable": ("", "let xs: list[Box] = [a]\nfor b in xs do: { b.n = 8 }", "DS"),
    "enumerate": ("", "let xs: list[Box] = [a]\nfor i, b in enumerate(xs) do: { b.n = 8 }", "DS"),
    "dict items": ("", "let d: dict[str, Box] = {\"k\": a}\nfor k, b in d do: { b.n = 8 }", "DS"),
    "parameter": ("define function f#(p: Box) -> None: { p.n = 8 }", "f#(a)", "DS"),
    "parameter, method": ("define function f#(p: Box) -> None: { p.set(8) }", "f#(a)", "DS"),
    "@ parameter": ("define function f#(@p): { p.n = 8 }", "let b := a\nf#(@b)", "D"),
    "@ passed on": ("define function f#(@p): { p.n = 8 }\ndefine function on#(@p): { f#(@p) }", "let b := a\non#(@b)", "D"),
    "@ of an element": ("define function f#(@p): { p.n = 8 }", "let xs: list[Box] = [a]\nf#(@xs[0])", "D"),
    "closure, by value": ("", "let b := a\nlet c := define lambda function<<b>>() -> None: { b.n = 8 }\nc()", "DS"),
    "closure, by reference": ("", "let b := a\nlet c := define lambda function<<@b>>() -> None: { b.n = 8 }\nc()", "DS"),
    "map callback": ("", "let xs: list[Box] = [a]\nlet ys: list[int] = xs.map(define lambda function(p: Box) -> int: { p.n = 8  return 1 })", "DS"),
    "switch branch": ("", "let b := a\nswitch b.n: {\ncase 5 then do: { b.n = 8 break }\ndefault do: { break }\n}", "DS"),
}


def rule_const():
    give = BOX + "define function give(b: Box) -> Box: { return b }\n"
    for place, (body, y, modes) in CONST.items():
        for how, stmt in (("field", f"{y}.n = 8"), ("method", f"{y}.set(8)"), ("+=", f"{y}.n += 1")):
            yield cell("const object", place, how, "", f"let const a := Box(5)\n{body}\n{stmt}\nout({y}.n)", None, ("ConstError",), modes)
        const_place = place in ("tuple",)  # a tuple cannot be changed, and what is read from it is const as well
        yield cell("const object", place, "not const before", "", f"let a := Box(5)\n{body}\n{y}.n = 8\nout({y}.n)", None if const_place else "8", ("ConstError",) if const_place else None, modes)
        if y != "a":
            yield cell("const object", place, "$ copy may change", "", f"let const a := Box(5)\n{body}\nlet z := ${y}\nz.n = 8\nout(z.n, a.n)", "8 5", None, modes)
    for place, (decl, body, modes) in CONST_BODY.items():
        yield cell("const object", place, "field", decl, f"let const a := Box(5)\n{body}\nout(a.n)", None, ("ConstError",), modes)
        yield cell("const object", place, "control: not const", decl, f"let a := Box(5)\n{body}\nout(a.n)", "8", None, modes)
    rule_const.prelude = give


# what is reached through a const object `h` that a list holds is const too, however deep (k is hs[0])
DEEP = {
    "field": ("k.b.n = 8", "DS"),
    "field read back": ("let b := k.b\nb.n = 8", "DS"),
    "method of a field": ("k.b.set(8)", "DS"),
    "element of a field": ("k.items[0].n = 8", "DS"),
    "element read back": ("let b := k.items[0]\nb.n = 8", "DS"),
    "loop over a field": ("for b in k.items do: { b.n = 8 }", "DS"),
    "argument": ("poke(k.b)", "DS"),
    "list argument": ("poke_first(k.items)", "DS"),
    "copy of a field list": ("let ys: list[Box] = k.items\nys[0].n = 8", "DS"),
    "comprehension over a field": ("let ys: list[Box] = [b for b in k.items]\nys[0].n = 8", "DS"),
    "list of a field": ("let ys: list[Box] = [k.b]\nys[0].n = 8", "DS"),
    "ternary": ("let b: Box = k.b if k.b.n > 0 else k.items[0]\nb.n = 8", "DS"),
    "unpacked let": ("let b, w = (k.b, 1)\nb.n = 8 + w - 1", "DS"),
    "unpacked let, the object": ("let j, w = (hs[0], 1)\nj.b.n = 8 + w - 1", "DS"),
    "unpacked assignment": ("let b: Box = Box(1)\nlet w: int = 0\nb, w = (k.items[0], 1)\nb.n = 8 + w - 1", "DS"),
    "unpacked result": ("let b: Box = Box(1)\nlet w: int = 0\nb, w = pack(k.b)\nb.n = 8 + w - 1", "DS"),
    "method, local from a field": ("k.by_field()", "DS"),
    "method, local from an element": ("k.by_item()", "DS"),
    "method, method of a local": ("k.by_set()", "DS"),
    "method, argument": ("k.by_arg()", "DS"),
    "method, list argument": ("k.by_list_arg()", "DS"),
    "method, stored in a list": ("k.by_store()", "DS"),
    "method, loop": ("k.by_loop()", "DS"),
    "method, self given away": ("k.by_self()", "DS"),
    "method, through another method": ("k.by_method()", "DS"),
    "method, inherited": ("let const e := Deeper(h.b)\nlet es: list[Deep] = [e if length(hs) > 5 else hs[0]]\nes[0].by_field()", "DS"),
    "method result": ("let b := k.give()\nb.n = 8", "DS"),
    "method result, list": ("let ys: list[Box] = k.gives()\nys[0].n = 8", "DS"),
}
DEEP_DECL = """define class Deep: {
#public:
define function __construct__(b: Box) -> object: {
let self.b: Box = b
let self.items: list[Box] = [b]
}
define function by_field() -> None: {
let b: Box = self.b
b.n = 8
}
define function by_item() -> None: {
let b: Box = self.items[0]
b.n = 8
}
define function by_set() -> None: {
let b: Box = self.b
b.set(8)
}
define function by_arg() -> None: { poke(self.b) }
define function by_list_arg() -> None: { poke_first(self.items) }
define function by_store() -> None: {
let ys: list[Box] = [self.b]
ys[0].n = 8
}
define function by_loop() -> None: { for b in self.items do: { b.n = 8 } }
define function by_self() -> None: { poke_deep(self) }
define function by_method() -> None: { self.by_field() }
define function give() -> Box: { return self.b }
define function gives() -> list[Box]: { return self.items }
#protected:
#private:
}
define class Deeper: inherits Deep: {
#public:
define function __construct__(b: Box) -> object: { super().__construct__(b) }
#protected:
#private:
}
define function poke(b: Box) -> None: { b.n = 8 }
define function poke_deep(d: Deep) -> None: { d.b.n = 8 }
define function pack(b: Box) -> tuple[Box, int]: { return (b, 1) }
define function poke_first(bs: list[Box]) -> None: { bs[0].n = 8 }
"""


def rule_const_deep():
    for place, (body, modes) in DEEP.items():
        for const in ("const ", ""):
            yield cell("const object, deep", place, "write" if const else "control: not const", "",
                       f"let {const}h := Deep(Box(5))\nlet hs: list[Deep] = [h]\nlet k := hs[0]\n{body}\nout(h.b.n)", None if const else "8", ("ConstError",) if const else None, modes)
    rule_const_deep.prelude = BOX + DEEP_DECL


# ---------------------------------------------------------------- rule: a plain binding copies the container, @ and [t] share it, $ copies all
def rule_copy():
    K = {  # place: (declarations, body that makes ys out of xs and changes ys, xs afterwards)
        "let": ("", "let ys: list[int] = xs\nys.append(9)", "[1, 2]"),
        ":=": ("", "let ys := xs\nys.append(9)", "[1, 2]"),
        "assignment": ("", "let ys: list[int] = []\nys = xs\nys.append(9)", "[1, 2]"),
        "multi let": ("", "let w, ys := 1, xs\nys.append(9)", "[1, 2]"),
        "parameter": ("define function f#(p: list[int]) -> None: { p.append(9) }", "f#(xs)", "[1, 2]"),
        "function result": ("define function f#(p: list[int]) -> list[int]: { return p }", "let ys := f#(xs)\nys.append(9)", "[1, 2]"),
        "@ parameter": ("define function f#(@p: list[int]) -> None: { p.append(9) }", "f#(@xs)", "[1, 2, 9]"),
        "@ passed on": ("define function f#(@p: list[int]) -> None: { p.append(9) }\ndefine function on#(@p: list[int]) -> None: { f#(@p) }", "on#(@xs)", "[1, 2, 9]"),
        "in a list": ("", "let l: list[list[int]] = [xs]\nl[0].append(9)", "[1, 2, 9]"),
        "in a list, $": ("", "let l: list[list[int]] = [$xs]\nl[0].append(9)", "[1, 2]"),
        "appended": ("", "let l: list[list[int]] = []\nl.append(xs)\nl[0].append(9)", "[1, 2, 9]"),
        "in a dict": ("", "let d: dict[str, list[int]] = {\"k\": xs}\nd[\"k\"].append(9)", "[1, 2, 9]"),
        "closure, by value": ("", "let c := define lambda function<<xs>>() -> None: { xs.append(9) }\nc()", "[1, 2]"),
        "closure, by reference": ("", "let c := define lambda function<<@xs>>() -> None: { xs.append(9) }\nc()", "[1, 2, 9]"),
        "$ let": ("", "let ys := $xs\nys.append(9)", "[1, 2]"),
        "element of the copy": ("", "let ys := xs\nys[0] = 9", "[1, 2]"),
    }
    for place, (decl, body, want) in K.items():
        yield cell("copy or share", place, "list", decl, "let xs: list[int] = [1, 2]\n" + body + "\nout(xs)", want)
    for place, body, want in (("let", "let m := l", "[[1, 9]]"), (":= $", "let m := $l", "[[1]]"), ("slice", "let m := l[0:1]", "[[1, 9]]")):
        yield cell("copy or share", place, "inner list", "", f"let l: list[list[int]] = [[1]]\n{body}\nm[0].append(9)\nout(l)", want)


# ---------------------------------------------------------------- rule: a dict owns its keys, a key that leaves it is the caller's own string
def rule_keys():
    OUT = {  # place: (body that takes the key `ab` out as `xs[0]`, modes)
        "keys()": ("let xs: list[str] = d.keys()", "DS"), "sorted_keys()": ("let xs: list[str] = d.sorted_keys()", "DS"),
        "list(d)": ("let xs: list[str] = list(d)", "DS"),
        "comprehension": ("let xs: list[str] = [k for k in d]", "DS"), "comprehension, k and v": ("let xs: list[str] = [k for k, v in d]", "DS"),
        "comprehension, ternary": ("let xs: list[str] = [k if v > 0 else \"z\" for k, v in d]", "DS"),
        "find_key": ("let xs = [d.find_key(1)]", "D"), "key_of_max": ("let xs: list[str] = [d.key_of_max()]", "DS"), "key_of_min": ("let xs: list[str] = [d.key_of_min()]", "DS"),
        "loop, append": ("let xs: list[str] = []\nfor k in d do: { xs.append(k) }", "DS"), "loop, k and v": ("let xs: list[str] = []\nfor k, const v in d do: { if v > 0: { xs.append(k) } }", "DS"),
    }
    for place, (body, modes) in OUT.items():
        for how, changed in (("upper()", "AB"), ('append("z")', "abz"), ('replace("a", "q")', "qb")):
            for key, make in (("", 'let s: str = "a" + "b"\nlet d: dict[str, int] = {}\nd[s] = 1\n'), (", literal key", 'let d: dict[str, int] = {"ab": 1}\n')):
                yield cell("dict owns its keys", place, how + key, "", make + body + f'\nxs[0].{how}\nout(xs[0], d.has_key("ab"), length(d))', changed + " true 1", None, modes)


# ---------------------------------------------------------------- rule: every plain binding of an existing object runs __copy__, a fresh object does not
HOOK = """define class Cp: {
#public:
define function __construct__(n: int) -> object: { let self.n: int = n }
define function __copy__() -> Cp: { return Cp(self.n + 1) }
#protected:
#private:
}
define class HCp: {
#public:
define function __construct__() -> object: { let self.c: Cp = Cp(0) }
#protected:
#private:
}
define function argn(p: Cp) -> int: { return p.n }
"""


def rule_hook():
    K = {
        "let": ("let b: Cp = a", "b.n"), ":=": ("let b := a", "b.n"), "assignment": ("let b: Cp = Cp(50)\nb = a", "b.n"),
        "second name of a let": ("let w, b := 1, a", "b.n"), "multi assignment": ("let w: Cp, b: Cp = Cp(50), Cp(50)\nw, b = Cp(60), a", "b.n"),
        "parameter": ("", "argn(a)"), "append": ("let xs: list[Cp] = []\nxs.append(a)", "xs[0].n"),
        "element store": ("let xs: list[Cp] = [Cp(50)]\nxs[0] = a", "xs[0].n"), "field store": ("let h := HCp()\nh.c = a", "h.c.n"),
        "dict store": ("let d: dict[str, Cp] = {}\nd[\"k\"] = a", "d[\"k\"].n"),
        "loop variable": ("let r: int = 0\nlet xs: list[Cp] = []\nxs.append(a)\nfor const b in xs do: { r = b.n }", "r - 1"),
    }
    for place, (body, read) in K.items():
        yield cell("__copy__ runs", place, "existing object", "", f"let a := Cp(1)\n{body}\nout({read})", "2")
    F = {"let": ("let b := Cp(1)", "b.n"), "parameter": ("", "argn(Cp(1))"), "append": ("let xs: list[Cp] = []\nxs.append(Cp(1))", "xs[0].n"),
         "field store": ("let h := HCp()\nh.c = Cp(1)", "h.c.n"), "list literal": ("let xs: list[Cp] = [Cp(1)]", "xs[0].n")}
    for place, (body, read) in F.items():
        yield cell("__copy__ runs", place, "fresh object: no copy", "", f"{body}\nout({read})", "1")
    rule_hook.prelude = HOOK


# ---------------------------------------------------------------- rule: __destruct__ runs once, when the last owner's scope ends
DTOR = """let deaths: int = 0
define class D: {
#public:
define function __construct__(n: int) -> object: { let self.n: int = n }
define function __destruct__() -> None: { deaths += 1 }
#protected:
#private:
}
define class HD: {
#public:
define function __construct__(d: D) -> object: { let self.d: D = d }
#protected:
#private:
}
define function takes(d: D) -> int: { return d.n }
define function makes() -> D: { let d := D(3)  return d }
"""


def rule_dtor():
    K = {  # place: (body of the function in which one object lives)
        "variable": "let d := D(1)", "two names": "let d := D(1)\nlet e := d", "list": "let xs: list[D] = [D(1)]", "append": "let xs: list[D] = []\nxs.append(D(1))",
        "dict": "let m: dict[str, D] = {\"k\": D(1)}", "field": "let h := HD(D(1))", "field of a variable": "let d := D(1)\nlet h := HD(d)",
        "tuple": "let t: tuple[int, D] = (1, D(1))", "argument": "let n: int = takes(D(1))", "returned": "let d := makes()", "block": "if length(\"a\") === 1: { let d := D(1) }",
        "replaced": "let d: D = D(1)\nd = D(2)\ndeaths -= 1", "popped": "let xs: list[D] = [D(1)]\nlet d := xs.pop()", "cleared": "let xs: list[D] = [D(1)]\nxs.clear()",
        "closure": "let d := D(1)\nlet c := define lambda function<<d>>() -> int: { return d.n }\nlet n: int = c()",
        "loop body": "for const i in 0..1 do: { let d := D(i) }", "loop with skip": "for const i in 0..1 do: { let d := D(i)\nif i === 0: { skip }\nlet n: int = 1 }",
        "loop with break": "while true do: { let d := D(1)  break }", "early return": "let d := D(1)\nif d.n === 1: { return }\nlet n: int = d.n",
        "exception": "try: {\nlet d := D(1)\nthrow ValueError(\"x\")\n} catch ValueError as e do: { let n: int = 1 }",
        "exception in a call": "try: { let n: int = takes(D(1)) // 0 } catch DivisionByZeroError as e do: { let n: int = 1 }",
    }
    for place, body in K.items():
        yield cell("__destruct__ once", place, "one object", f"define function w#() -> None: {{\n{body}\n}}", "let was: int = deaths\nw#()\nout(deaths - was)", "1")
    rule_dtor.prelude = DTOR


# ---------------------------------------------------------------- rule: `is` picks the branch of the value's type, in any order and any place
def rule_is():
    KINDS = {"int": ("1", "i"), "float": ("1.5", "f"), "str": ('"s"', "s"), "None": ("None", "n"), "list[int]": ("[1]", "l"), "bool": ("true", "b")}
    UNIONS = [("int", "float"), ("int", "str"), ("int", "None"), ("float", "str", "None"), ("int", "float", "str"), ("int", "list[int]"), ("bool", "int")]
    PLACES = {  # how the value reaches the tested expression `x`
        "parameter": ("define function f#(const x: T) -> str: {\nTESTS\nreturn \"none\"\n}", "out(f#(V))"),
        "variable": ("define function f#(const p: T) -> str: {\nlet x: T = p\nTESTS\nreturn \"none\"\n}", "out(f#(V))"),
        "field": ("define class F#: {\n#public:\ndefine function __construct__(p: T) -> object: { let self.x: T = p }\ndefine function f() -> str: {\nlet const x: T = self.x\nTESTS\nreturn \"none\"\n}\n#protected:\n#private:\n}", "let o := F#(V)\nout(o.f())"),
        "element": ("define function f#(const xs: list[T]) -> str: {\nlet const x: T = xs[0]\nTESTS\nreturn \"none\"\n}", "let xs: list[T] = [V]\nout(f#(xs))"),
        "loop variable": ("define function f#(const xs: list[T]) -> str: {\nfor const x in xs do: {\nTESTS\n}\nreturn \"none\"\n}", "let xs: list[T] = [V]\nout(f#(xs))"),
        "function result": ("define function g#(const p: T) -> T: { return p }\ndefine function f#(const p: T) -> str: {\nlet const x: T = g#(p)\nTESTS\nreturn \"none\"\n}", "out(f#(V))"),
    }
    for members in UNIONS:
        T = " | ".join(members)
        for order in (members, members[::-1]):
            ret = lambda k: f"return \"{KINDS[k][1]}\""
            shapes = {
                "if, if": "\n".join(f"if x is {k}: {{ {ret(k)} }}" for k in order),
                "if, elif": " ".join(("if" if i == 0 else "elif") + f" x is {k}: {{ {ret(k)} }}" for i, k in enumerate(order)),
                "is not": f"if x is not {order[0]}: {{\n" + "\n".join(f"if x is {k}: {{ {ret(k)} }}" for k in order[1:]) + f"\n}}\nelse: {{ {ret(order[0])} }}",
            }
            for shape, tests in shapes.items():
                for place, (decl, body) in PLACES.items():
                    for k in members:
                        fill = lambda s: re.sub(r"\b(T|V|TESTS)\b", lambda m: {"T": T, "V": KINDS[k][0], "TESTS": tests}[m[0]], s)
                        yield cell("is", place, f"{shape}: {' then '.join(order)} on {k}", fill(decl), fill(body), KINDS[k][1])


# ---------------------------------------------------------------- rule: a declared int / uint8 raises when the result does not fit
def rule_overflow():
    K = {
        "variable": ("", "let x: T = M\nx OP", "x", "DS"), "global": ("let g#: T = M", "g# OP", "g#", "DS"),
        "field": ("define class H#: {\n#public:\ndefine function __construct__() -> object: { let self.f: T = M }\n#protected:\n#private:\n}", "let h := H#()\nh.f OP", "h.f", "DS"),
        "element": ("", "let xs: list[T] = [M]\nxs[0] OP", "xs[0]", "DS"), "dict value": ("", "let d: dict[str, T] = {\"k\": M}\nd[\"k\"] OP", "d[\"k\"]", "DS"),
        "typed @ parameter": ("define function f#(@p: T) -> None: { p OP }", "let x: T = M\nf#(@x)", "x", "DS"),
        "@ parameter": ("define function f#(@p): { p OP }", "let x: T = M\nf#(@x)", "x", "D"),
        "closure <<@x>>": ("", "let x: T = M\nlet c := define lambda function<<@x>>() -> None: { x OP }\nc()", "x", "DS"),
        "loop": ("", "let x: T = M\nfor const i in 0..3 do: { x OP }", "x", "DS"),
    }
    for T, top, err in (("int", "9223372036854775807", ("TypeError", "OverflowError")), ("uint8", "uint8(255)", ("OverflowError", "TypeError"))):
        one = "1" if T == "int" else "uint8(1)"
        for op in (f"+= {one}", "*= " + one.replace("1", "2"), "++"):
            for place, (decl, body, read, modes) in K.items():
                for M, want in ((top, None), ({"int": "2", "uint8": "uint8(2)"}[T], "ok")):
                    n = 3 if place == "loop" else 1
                    v = 2 + n if op[0] == "+" else 2 * 2 ** n
                    fill = lambda s: re.sub(r"\b(T|M|OP)\b", lambda m: {"T": T, "M": M, "OP": op}[m[0]], s).replace(" ++", "++")
                    if T == "uint8" and "D" in modes and "S" not in modes:
                        continue
                    yield cell("overflow raises", place, f"{T} {op}" + (" (control)" if want else ""), fill(decl), fill(body) + f"\nout({read})", str(v) if want else None, None if want else err, modes if T == "int" else "S")


# ---------------------------------------------------------------- rule: operands and arguments run from left to right, once each
def rule_order():
    pre = """let trace: list[int] = []
define function t(n: int) -> int: { trace.append(n)  return n }
define function three(a: int, b: int, c: int) -> int: { return a + b + c }
define class O: {
#public:
define function __construct__(a: int, b: int, c: int) -> object: { let self.v: int = a + b + c }
define function m(a: int, b: int) -> int: { return a + b }
#protected:
#private:
}
define function mk(n: int) -> O: { trace.append(n)  return O(0, 0, 0) }
define function ls(n: int) -> list[int]: { trace.append(n)  return [7, 8, 9, 10] }
"""
    K = {
        "+": ("let r := t(1) + t(2) + t(3)", "1, 2, 3"), "mixed": ("let r := t(1) - t(2) * t(3)", "1, 2, 3"), "parentheses": ("let r := t(1) * (t(2) + t(3))", "1, 2, 3"),
        "comparison": ("let r := t(1) < t(2)", "1, 2"), "and": ("let r := t(1) > 5 and t(2) > 0", "1"), "or": ("let r := t(1) < 5 or t(2) > 0", "1"),
        "arguments": ("let r := three(t(1), t(2), t(3))", "1, 2, 3"), "keyword arguments": ("let r := three(%c = t(1), %a = t(2), %b = t(3))", "1, 2, 3"),
        "constructor": ("let r := O(t(1), t(2), t(3))", "1, 2, 3"), "method": ("let r := mk(1).m(t(2), t(3))", "1, 2, 3"), "list": ("let r: list[int] = [t(1), t(2), t(3)]", "1, 2, 3"),
        "tuple": ("let r: tuple[int, int] = (t(1), t(2))", "1, 2"), "dict": ("let r: dict[int, int] = {t(1): t(2), t(3): t(4)}", "1, 2, 3, 4"),
        "index": ("let r := ls(1)[t(2)]", "1, 2"), "slice": ("let r := ls(1)[t(1):t(3)]", "1, 1, 3"), "multi let": ("let a, b := t(1), t(2)", "1, 2"),
        "f-string": ("let r := f\"{t(1)} {t(2)}\"", "1, 2"), "ternary": ("let r := t(1) if t(2) > 0 else t(3)", "2, 1"), "nested call": ("let r := three(t(1), three(t(2), t(3), t(4)), t(5))", "1, 2, 3, 4, 5"),
        "builtin call": ("let r := max(t(1), t(2), t(3))", "1, 2, 3"), "range": ("for const i in t(1)..t(3) do: { trace.append(0) }", "1, 3, 0, 0"),
        "compound store": ("let xs: list[int] = [0, 0]\nxs[t(1)] += t(5)", "1, 5"),
    }
    for place, (body, want) in K.items():
        yield cell("left to right", place, "order", "", "trace.clear()\n" + body + "\nout(trace)", f"[{want}]")
    rule_order.prelude = pre


# ---------------------------------------------------------------- rule: a reference to a removed element raises ReferenceError
def rule_dead():
    K = {"cleared list": ("let xs: list[int] = [1, 2]\nlet r = @xs[1]", "xs.clear()"), "popped": ("let xs: list[int] = [1, 2]\nlet r = @xs[1]", "xs.pop()"),
         "deleted key": ("let d: dict[str, int] = {\"k\": 1}\nlet r = @d[\"k\"]", "delete d[\"k\"]"), "cleared dict": ("let d: dict[str, int] = {\"k\": 1}\nlet r = @d[\"k\"]", "d.clear()")}
    for place, (mk, kill) in K.items():
        yield cell("dead reference", place, "read", "", f"{mk}\n{kill}\nout(r)", None, ("ReferenceError",), "D")
        yield cell("dead reference", place, "write", "", f"{mk}\n{kill}\nr = 5\nout(1)", None, ("ReferenceError",), "D")
        yield cell("dead reference", place, "control: alive", "", f"{mk}\nr = 5\nout(r)", "5", None, "D")


# ---------------------------------------------------------------- rule: a parameter of a union type holds exactly the value it was given (strict native makes one C++ copy per member type, src/strict_union_copies.cpp)
def rule_union():
    V = {"int": ("3", "integer 3", "INT"), "float": ("2.5", "float 2.5", "FLOAT"), "str": ("\"ab\"", "string ab", "STR"), "bool": ("true", "boolean true", "BOOL")}
    show = "typeof(p) + \" \" + string(p)"
    F = f"define function f#(p: U) -> str: {{ return {show} }}"
    cls = "define class C#: {\n#public:\ndefine function m(p: U) -> str: { return " + show + " }\n#protected:\n#private:\n}"
    # place: (declarations, the call with A for the argument, what is printed: S the value, K the member type's name, O the same for the value the body stores)
    K = {
        "read": (F, "f#(A)", "S"), "const": (F.replace("(p:", "(const p:"), "f#(A)", "S"), "$": (F.replace("(p:", "($p:"), "f#(A)", "S"),
        "type name": ("define type T# = U\n" + F.replace(": U", ": T#"), "f#(A)", "S"),
        "named argument": (F.replace("(p: U)", "(n: int, p: U)"), "f#(%p = A, %n = 1)", "S"), "after a default": (F.replace("(p: U)", "(p: U, n: int = 1)"), "f#(A)", "S"),
        "default value": (F.replace("p: U", "p: U = I"), "f#(A)", "S"), "default taken": (F.replace("p: U", "p: U = I"), "f#()", "O"),
        "return p": ("define function f#(p: U) -> U: { return p }\ndefine function g#(p: U) -> str: { return " + show + " }", "g#(f#(A))", "S"),
        "is": ("define function f#(p: U) -> str: { TESTS\nreturn \"none\" }", "f#(A)", "K"), "is not": ("define function f#(p: U) -> str: { if not (p is M): { return \"other\" }\nreturn \"first\" }", "f#(A)", "N"),
        "is as": ("define function f#(p: U) -> str: { if p is M as const n: { return \"first \" + string(n) }\nreturn \"other \" + string(p) }", "f#(A)", "NS"),
        "assigned": (F.replace("{ return", "{ p = I\nreturn"), "f#(A)", "O"), "assigned in a branch": (F.replace("{ return", "{ if p is M: { p = I }\nelse: { p = I }\nreturn"), "f#(A)", "O"),
        "multi assignment": (F.replace("(p: U)", "(p: U, n: int)").replace("{ return", "{ p, n = I, 2\nreturn"), "f#(A, 1)", "O"),
        "written through @": ("define function st#(@q: U) -> None: { q = I }\n" + F.replace("{ return", "{ st#(@p)\nreturn"), "f#(A)", "O"),
        "written by a closure": (F.replace("{ return", "{ let c := define lambda function<<@p>>() -> None: { p = I }\nc()\nreturn"), "f#(A)", "O"),
        "read by a closure": (F.replace(f"return {show}", f"let c := define lambda function<<p>>() -> str: {{ return {show} }}\nreturn c()"), "f#(A)", "S"),
        "passed on": (F + "\ndefine function g#(p: U) -> str: { return f#(p) }", "g#(A)", "S"), "recursion": (F.replace("(p: U)", "(p: U, n: int)").replace("{ return", "{ if n > 0: { return f#(p, n - 1) }\nreturn"), "f#(A, 2)", "S"),
        "in a list": (F.replace(f"return {show}", "let xs: list[U] = [p, I]\nxs.append(p)\nreturn typeof(xs[2]) + \" \" + string(xs[2])"), "f#(A)", "S"),
        "two parameters": (F.replace("(p: U)", "(q: U, p: U)"), "f#(I, A)", "S"), "three parameters": (F.replace("(p: U)", "(q: U, r: U, p: U)"), "f#(I, I, A)", "S"),
        "function value": (F, "h(A)", "S"), "method": (cls, "C#().m(A)", "S"), "overload": (F + "\ndefine function f#(p: list[int]) -> str: { return \"list\" }", "f#(A)", "S"),
        "generic caller": (F + "\ndefine function g#[T: U](v: T) -> str: { return f#(v) }", "g#(A)", "S"), "spawn": (F, "(spawn f#(A)).join()", "S"),
        "f-string and str()": (F.replace(show, "f\"{typeof(p)} {p}\""), "f#(A)", "S"), "error message": (F.replace(f"return {show}", f"throw ValueError({show})"), "f#(A)", "E"),
    }
    for U in ("int | float", "str | int", "float | str", "int | float | str", "bool | str"):
        ms = U.split(" | ")
        for m in ms + (["int"] if U == "float | str" else []):  # an int given to `float | str` becomes a float
            val, shown, kind = V[m]
            if m not in ms:
                shown, kind = "float 3.0", "FLOAT"
            init, ishown, _ = V[ms[1] if kind.lower() == ms[0] else ms[0]]  # what the body stores: a value of another member type
            for how in ("literal", "variable", "union variable"):
                if m not in ms and how == "union variable":
                    continue
                for place, (decl, call, want) in K.items():
                    pre = "" if how == "literal" else f"let a: {m if how == 'variable' else U} = {val}\n"
                    tests = "\n".join(f"if p is {x}: {{ return \"{x.upper()}\" }}" for x in ms)
                    fill = lambda t: re.sub(r"\b(U|I|A|M|TESTS)\b", lambda g: {"U": U, "I": init, "A": val if how == "literal" else "a", "M": ms[0], "TESTS": tests}[g[0]], t)
                    first = kind.lower() == ms[0]
                    exp = {"S": shown, "O": ishown, "K": kind, "N": "first" if first else "other", "NS": ("first " if first else "other ") + shown.split(" ", 1)[1], "E": None}[want]
                    body = pre + ("let h := f#\n" if place == "function value" else "")
                    if want == "E":
                        yield cell("union parameter", place, f"{U}, {m} {how}", fill(decl), body + f"try: {{ out({fill(call)}) }} catch ValueError as e do: {{ out(e.message) }}", shown)
                    else:
                        yield cell("union parameter", place, f"{U}, {m} {how}", fill(decl), body + f"out({fill(call)})", exp)


# ---------------------------------------------------------------- rules of 30 Dec 2026: unpacking copies texts and lists, an inferred list of ints is one, callbacks over a const list may not change its objects
def rule_dec30():
    rule_dec30.prelude = ("define class Bx: {\n#public:\ndefine function __construct__(n: int) -> object: { let self.n: int = n }\ndefine function bump() -> int: { self.n = 8 return self.n }\n#protected:\n#private:\n}\n"
                          "define function touch(b: Bx) -> int: { b.n = 8 return b.n }")
    L = "let xs: list[list[int]] = [[1], [2]]\n"
    S = "let ss: list[str] = [\"ab\", \"cd\"]\n"
    # place: (what stands before, the statement that gives a and b)
    for place, how in {"let": "let a, b = SRC", "assignment": "let a: T = I\nlet b: T = I\na, b = SRC"}.items():
        for src, pre in {"a variable": "", "a slice": "[0:2]"}.items():
            of = lambda n, T, I: how.replace("T", T).replace("I", I).replace("SRC", n + pre)
            yield cell("unpacking copies", place, f"list of {src}, changed", "", L + of("xs", "list[int]", "[0]") + "\na.append(5)\nout(a, b, xs)", "[1, 5] [2] [[1], [2]]")
            yield cell("unpacking copies", place, f"list of {src}, source changed", "", L + of("xs", "list[int]", "[0]") + "\nxs[1].append(5)\nout(a, b, xs)", "[1] [2] [[1], [2, 5]]")
            yield cell("unpacking copies", place, f"text of {src}, changed", "", S + of("ss", "str", "\"\"") + "\na.append(\"x\")\nout(a, b, ss)", "abx cd [\"ab\", \"cd\"]")
    top = "9223372036854775807"
    for place, stmt in {"compound": "h[0] += 1", "plain": "h[0] = h[0] + 1", "append": "h.append(h[0] + 1)", "times": "h[0] *= 2"}.items():
        for how, mk in {"inferred": f"let h := [{top}, 1]", "declared": f"let h: list[int] = [{top}, 1]"}.items():
            yield cell("list of ints", place, how, "", f"{mk}\n{stmt}\nout(h[0])", None, ("TypeError",), "S")
            yield cell("list of ints", place, how + " (control)", "", f"{mk}\n{stmt.replace('h[0]', 'h[1]')}\nout(length(h) > 1)", "true", None, "S")
    F = {"map": "out(ps.map(FN))", "filter": "out(length(ps.filter(PRED)))", "each": "ps.each(DO)\nout(1)"}
    for place, stmt in F.items():
        for how, act in {"field store": "p.n = 8", "method": "p.bump()"}.items():
            fill = lambda t: t.replace("FN", "define lambda function(p: Bx) -> int: { " + act + " return 1 }").replace("PRED", "define lambda function(p: Bx) -> bool: { " + act + " return true }").replace("DO", "define lambda function(p: Bx) -> None: { " + act + " }")
            yield cell("const list in callbacks", place, how, "", "let const ps: list[Bx] = [Bx(1)]\n" + fill(stmt), None, ("ConstError",))
            yield cell("const list in callbacks", place, how + " (control)", "", "let ps: list[Bx] = [Bx(1)]\n" + fill(stmt), "[1]" if place == "map" else "1")


# ---------------------------------------------------------------- rule: a const, and every place inside one, cannot be written through a reference (`@`)
_OBJ = "define class H#: {\n#public:\ndefine function __construct__() -> object: {\nlet FCself.f: T = I\nlet self.l: list[T] = [I]\n}\n#protected:\n#private:\n}"
_FN = "define function f#(PARAM) -> T: {\nWRITE\nreturn P\n}"
# place: (declarations, body, P). C is "const " or nothing; WRITE one of the ways below; a place whose text is in the declarations gets the write there
CONST_PLACE = {
    "let": ("", "let Cx: T = I\nWRITE\nout(P)", "x"),
    "global": ("let Cg#: T = I", "WRITE\nout(P)", "g#"),
    "parameter": (_FN.replace("PARAM", "Cx: T"), "out(f#(I))", "x"),
    "loop variable": ("", "for Cx in [I] do: {\nWRITE\nout(P)\n}", "x"),
    "second loop variable": ("", "for const _i, Cx in enumerate([I]) do: {\nWRITE\nout(P)\n}", "x"),
    "element": ("", "let Cxs: list[T] = [I]\nWRITE\nout(P)", "xs[0]"),
    "element of a parameter": (_FN.replace("PARAM", "Cxs: list[T]"), "out(f#([I]))", "xs[0]"),
    "dict value of a parameter": (_FN.replace("PARAM", "Cd: dict[str, T]"), "out(f#({\"k\": I}))", "d[\"k\"]"),
    "element of an element": (_FN.replace("PARAM", "Cxs: list[list[T]]"), "out(f#([[I]]))", "xs[0][0]"),
    "field of a parameter": (_OBJ.replace("FC", "") + "\n" + _FN.replace("PARAM", "Ch: H#"), "out(f#(H#()))", "h.f"),
    "const field": (_OBJ.replace("FC", "C"), "let h: H# = H#()\nWRITE\nout(P)", "h.f"),
    "element of a field": (_OBJ.replace("FC", "") + "\n" + _FN.replace("PARAM", "Ch: H#"), "out(f#(H#()))", "h.l[0]"),
}
_W = "define function w#(@n: T) -> None: { n = V }"
# way: (declarations, statement)
CONST_WRITE = {
    "@ parameter": (_W, "w#(@P)"),
    "@ passed on": (_W + "\ndefine function w2#(@n: T) -> None: { w#(@n) }", "w2#(@P)"),
    "written on a branch": ("define function w#(@n: T, const go: bool) -> None: { if go: { n = V } }", "w#(@P, true)"),
    "method": ("define class M#: {\n#public:\ndefine function w(@n: T) -> None: { n = V }\n#protected:\n#private:\n}", "let m: M# = M#()\nm.w(@P)"),
    "constructor": ("define class M#: {\n#public:\ndefine function __construct__(@n: T) -> object: { n = V }\n#protected:\n#private:\n}", "let _m: M# = M#(@P)"),
    "function value": (_W, "let const fv: function[(@T) -> None] = w#\nfv(@P)"),
    "generic function": ("define function w#[U](@n: U, const v: U) -> None: { n = v }", "w#(@P, V)"),
    "lambda parameter": ("", "let const c := define lambda function(@n: T) -> None: { n = V }\nc(@P)"),
    "reference variable": ("", "let r: T = @P\nr = V"),
    "reference pointed again": ("", "let z: T = I\nlet r: T = @z\nr = @P\nr = V"),
    "swap, first": ("", "let z: T = V\nswap(@P, @z)"),
    "swap, second": ("", "let z: T = V\nswap(@z, @P)"),
}


def rule_const_ref():
    for T, I, V, shown in (("int", "1", "2", "2"), ("str", '"a"', '"b"', "b"), ("float", "1.5", "2.5", "2.5"), ("bool", "false", "true", "true")):
        for place, (decl, body, p) in CONST_PLACE.items():
            for way, (wdecl, stmt) in CONST_WRITE.items():
                if T in ("float", "bool") and way not in ("@ parameter", "reference variable"):
                    continue
                for const in ("const ", ""):
                    fill = lambda t: re.sub(r"\b(?:WRITE|T|I|V|P)\b|\bC(?=x|xs|g#|d:|h:)|(?<=let )C(?=self)", lambda m: {"T": T, "I": I, "V": V, "P": p, "C": const}[m[0]], t.replace("WRITE", stmt))
                    yield cell("const by reference", place, f"{T}, {way}" + ("" if const else " (control)"), "\n".join(x for x in (fill(wdecl), fill(decl)) if x), fill(body), None if const else shown, ("ConstError",) if const else None)
        for place, (decl, body, p) in CONST_PLACE.items():
            if re.fullmatch(r"x|g#", p):  # a const name stays where it is
                fill = lambda t: re.sub(r"\b(?:T|I|V|P)\b|\bC(?=x|g#)", lambda m: {"T": T, "I": I, "V": V, "P": p, "C": "const "}[m[0]], t.replace("WRITE", "let z: T = V\nP = @z"))
                yield cell("const by reference", place, f"{T}, pointed elsewhere", fill(decl), fill(body), None, ("ConstError",))
            if "[" not in p or T not in ("int", "str"):
                continue
            xs = p[:p.rindex("[")]  # the elements by a loop
            for const in ("const ", ""):
                loop = f"for _k, @v in {xs} do: {{ v = {V} }}" if '"k"' in p else f"for @v in {xs} do: {{ v = {V} }}"
                fill = lambda t: re.sub(r"\b(?:T|I|P)\b|\bC(?=x|xs|g#|d:|h:)", lambda m: {"T": T, "I": I, "P": p, "C": const}[m[0]], t.replace("WRITE", loop))
                yield cell("const by reference", place, f"{T}, loop by reference" + ("" if const else " (control)"), fill(decl), fill(body), None if const else shown, ("ConstError",) if const else None)


RULES = {f.__name__[5:]: f for f in (rule_store, rule_const, rule_const_deep, rule_copy, rule_hook, rule_dtor, rule_is, rule_overflow, rule_order, rule_dead, rule_keys, rule_union, rule_dec30, rule_const_ref)}

# ================================================================ running
def source(cells, prelude, strict):
    """one program: every cell in a function of its own; a cell's result is the line(s) between `@@ <id>` and the next one"""
    s = ("#mode=strict\n" if strict else "") + prelude
    calls = ""
    for i, c in cells:
        sub = lambda t: re.sub(r"(?<=\w)#", str(i), t)
        body = re.sub(r"\bout\(", f"println(\"@@\", \"{i}\", ", sub(c.body))
        s += sub(c.decl) + ("\n" if c.decl else "")
        want = c.error or ()
        catch = f"}} catch Error as e do: {{ println(\"@@\", \"{i}\", \"!\", e.message) }}"
        if want:
            catch = f"}} catch {', '.join(want)} as e then do: {{ println(\"@@\", \"{i}\", \"!!\", e.message) }}\ncatch Error as e do: {{ println(\"@@\", \"{i}\", \"!\", e.message) }}"
        s += f"define function cell{i}() -> None: {{\ntry: {{\n{body}\n{catch}\n}}\n"
        calls += f"   cell{i}()\n"
    return s + "define function main() -> None: {\n" + calls + "}\n"


def run(cmd, cwd, timeout=60):
    try:
        with tc.SLOTS:
            p = subprocess.run(cmd, cwd=cwd, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=timeout, env=tc.in_slot())
        return p.returncode, p.stdout.decode("utf-8", "replace")
    except subprocess.TimeoutExpired:
        return 124, "timeout"


def results(text):
    r = {}
    for line in text.split("\n"):
        m = re.match(r"@@ (\d+) ?(.*)", line)
        if m:
            r[int(m[1])] = m[2]
    return r


def verdict(c, got):
    if got is None:
        return "nothing printed"
    if c.error:
        return None if got.startswith("!! ") else f"wrong error: {got[2:]}" if got.startswith("! ") else f"no error, printed {got}"
    return None if got == c.expect else f"error: {got.lstrip('! ')}" if got.startswith("!") else f"printed {got}, must be {c.expect}"


class Runner:
    def __init__(self, ymm, jobs, tmp, optimized):
        self.ymm, self.tmp, self.pool, self.n, self.optimized = ymm, tmp, cf.ThreadPoolExecutor(jobs), 0, optimized
        self.lock = threading.Lock()

    def prepare(self):  # the native half: the headers the emitted C++ needs, compiled once
        os.environ.setdefault("YLANG_HOME", HERE)
        self.env = tc.Env(self.ymm, tc.default_scratch(self.ymm))

    def build(self, p):
        """-> (binary or None, the first error)"""
        if self.optimized:
            rc, out = run([self.ymm, "-t", p, "-o", p + ".x"], os.path.dirname(p), 900)
            m = re.search(r"error.*", out)
            return (p + ".x", "") if os.path.exists(p + ".x") else (None, m[0] if m else out[-200:])
        rc, out = run([self.ymm, "--emit-cpp", p, "-o", p + ".cpp"], os.path.dirname(p))
        if not os.path.exists(p + ".cpp"):
            m = re.search(r"error.*", out)
            return None, m[0] if m else out[-200:]
        return tc.compile_cpp(self.env, p + ".cpp", open(p + ".cpp").read())

    def write(self, text):
        with self.lock:
            self.n += 1
            d = os.path.join(self.tmp, str(self.n))
        os.mkdir(d)
        p = os.path.join(d, "p.ymm")
        with open(p, "w") as f:
            f.write(text)
        return p

    def one(self, ic, prelude, strict):
        """a cell alone on the VM: (its result, None) or (None, why the program did not run)"""
        p = self.write(source([ic], prelude, strict))
        rc, out = run([self.ymm, "--quiet", p], os.path.dirname(p))
        r = results(out)
        if ic[0] in r:
            return r[ic[0]], None, p
        m = re.search(r"^error\[(\w+)[^\]]*\]: .*", out, re.M)
        return None, (m[0] if m else f"rc={rc} " + out[-200:].strip().replace("\n", " ")), p

    def backend(self, p):
        """which native backend takes the program: strict, old or None"""
        rc, out = run([self.ymm, "--emit-cpp", "--strict-report", p, "-o", p + ".cpp"], os.path.dirname(p))
        if rc or not os.path.exists(p + ".cpp"):
            m = re.search(r"^error\[?\w*\]?: .*", out, re.M)
            return None, m[0] if m else "not emitted"
        os.unlink(p + ".cpp")
        return ("strict" if "strict-native: yes" in out else "old"), ""

    def native(self, cells, prelude, strict):
        if not cells:
            return {}
        p = self.write(source(cells, prelude, strict))
        exe, why = self.build(p)
        if not exe:
            if len(cells) == 1:
                return {cells[0][0]: "! build: " + why}
            h = len(cells) // 2  # find the cell(s) that do not build
            return {**self.native(cells[:h], prelude, strict), **self.native(cells[h:], prelude, strict)}
        rc, out = run([exe], os.path.dirname(p))
        r = results(out)
        missing = [c for c in cells if c[0] not in r]
        if missing and len(cells) > 1:  # the program stopped in the first of them: that one alone, then the rest
            r.update(self.native(missing[:1], prelude, strict))
            r.update(self.native(missing[1:], prelude, strict))
        elif missing:
            r[cells[0][0]] = f"! stopped, rc={rc} " + out[-160:].replace("\n", " ")
        return r


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--ymm", default=os.path.join(HERE, "build/release/ymm"))
    ap.add_argument("-j", type=int, default=max(2, (os.cpu_count() or 4) // 2))
    ap.add_argument("--rule", action="append", choices=list(RULES))
    ap.add_argument("--vm-only", action="store_true")
    ap.add_argument("--optimized", action="store_true", help="build with `ymm -t` (-O3, about 15 times slower) instead of the cached -O0 build")
    ap.add_argument("--md")
    ap.add_argument("--show", type=int, help="print the program of the cell with this number")
    ap.add_argument("--batch", type=int, default=60, help="cells per native program")
    a = ap.parse_args()
    a.ymm = os.path.abspath(a.ymm)
    cells, prelude = [], {}
    for name, f in RULES.items():
        for c in f():
            cells.append((len(cells), c))
        prelude[name] = getattr(f, "prelude", "")
    rule_of = {}
    for name, f in RULES.items():
        for c in f():
            rule_of[c.rule] = name
    if a.show is not None:
        i, c = cells[a.show]
        print(source([(i, c)], prelude[rule_of[c.rule]], "S" == c.modes))
        return 0
    if a.rule:
        cells = [(i, c) for i, c in cells if rule_of[c.rule] in a.rule]
    bad = {}      # (mode, i) -> why
    refused = {}  # (mode, i) -> why a native build does not take the cell (not a failure: the program is told so)
    done = collections.Counter()
    with tempfile.TemporaryDirectory(prefix="ymm-rules-") as tmp:
        R = Runner(a.ymm, a.j, tmp, a.optimized)
        if not a.vm_only and not a.optimized:
            R.prepare()
        todo = [(m, ic) for ic in cells for m in "DS" if m in ic[1].modes]
        batches = collections.defaultdict(list)

        def vm(job):
            m, ic = job
            strict = m == "S"
            pre = prelude[rule_of[ic[1].rule]]
            got, why, p = R.one(ic, pre, strict)
            c = ic[1]
            v = None
            if got is None:
                v = None if strict and c.error and re.match(r"error\[S\d", why) else "did not run: " + why
                back = (None, "")
            else:
                v = verdict(c, got)
                back = (None, "") if a.vm_only else R.backend(p)
            return m, ic, v, got is not None, back

        for m, ic, v, ran, (back, why) in R.pool.map(vm, todo):
            mode = "dyn vm" if m == "D" else "strict vm"
            done[mode] += 1
            if v:
                bad[mode, ic[0]] = v
            if a.vm_only:
                continue
            nmode = "dyn native" if m == "D" else "strict native"
            if not ran:  # refused by the checker: the native build runs the same checker
                done[nmode] += 1
            elif back is None:
                refused[nmode, ic[0]] = why
            else:
                batches[nmode, rule_of[ic[1].rule], back].append(ic)
        jobs = []
        for (nmode, rule, back), ics in batches.items():
            for k in range(0, len(ics), a.batch):
                jobs.append((nmode, rule, ics[k:k + a.batch]))
        for (nmode, rule, ics), r in zip(jobs, cf.ThreadPoolExecutor(a.j).map(lambda j: R.native(j[2], prelude[j[1]], j[0] == "strict native"), jobs)):
            for i, c in ics:
                done[nmode] += 1
                v = verdict(c, r.get(i))
                if v:
                    bad[nmode, i] = v
    by_id = dict(cells)
    name = lambda i: f"{by_id[i].rule} / {by_id[i].place} / {by_id[i].case}"
    new = {k: v for k, v in bad.items() if f"{k[0]}|{name(k[1])}" not in KNOWN}
    ran = {f"{k[0]}|{name(k[1])}" for k in bad}
    fixed = [] if a.rule or a.vm_only else [k for k in KNOWN if k not in ran]
    for (mode, i), v in sorted(bad.items(), key=lambda x: (x[0][1], x[0][0])):
        print(f"{'FAIL ' if (mode, i) in new else 'known'} {mode:13} #{i} {name(i)}: {v[:200]}")
    for k in fixed:
        print("FIXED (take it out of KNOWN):", k)
    print(f"{len(cells)} cells: " + ", ".join(f"{m} {done[m] - sum(1 for k in bad if k[0] == m)}/{done[m]}" for m in MODES if done[m]) + f"; not built natively: {len(refused)}; new failures: {len(new)}")
    if a.md:
        table(a.md, cells, bad, refused, done)
    return 1 if new or fixed else 0


def table(path, cells, bad, refused, done):
    rows = collections.OrderedDict()
    for i, c in cells:
        rows.setdefault((c.rule, c.place), []).append((i, c))
    s = ["# The rule table", "", "Made by `scripts/rule_table.py --md docs/rule-table.md`: every rule in every place, with the expected result written down from the rule.",
         "A field reads `passed/run`; `-` = the place does not exist in that mode, `n refused` = `ymm -t` refuses the program and says why.", ""]
    s += ["Totals: " + ", ".join(f"{m} {done[m] - sum(1 for k in bad if k[0] == m)}/{done[m]}" for m in MODES) + ".", ""]
    last = None
    for (rule, place), cs in rows.items():
        if rule != last:
            s += ["", f"## {rule}", "", "| place | " + " | ".join(MODES) + " |", "|---|" + "---:|" * 4]
            last = rule
        f = []
        for m in MODES:
            own = [i for i, c in cs if ("D" if m.startswith("dyn") else "S") in c.modes]
            ref = sum(1 for i in own if (m, i) in refused)
            fail = sum(1 for i in own if (m, i) in bad)
            n = len(own) - ref
            f.append("-" if not own else (f"**{n - fail}/{n}**" if fail else f"{n}/{n}") + (f", {ref} refused" if ref else ""))
        s.append(f"| {place.replace('|', chr(92) + '|')} | " + " | ".join(f) + " |")
    if bad:
        s += ["", "## Open failures", ""] + [f"* `{m}` {cs_name(cells, i)}: {v[:160]}" for (m, i), v in sorted(bad.items(), key=lambda x: (x[0][1], x[0][0]))]
    with open(path, "w") as fh:
        fh.write("\n".join(s) + "\n")


def cs_name(cells, i):
    c = dict(cells)[i]
    return f"{c.rule} / {c.place} / {c.case}"


if __name__ == "__main__":
    sys.exit(main())
