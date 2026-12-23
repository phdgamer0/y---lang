#!/usr/bin/env python3
"""N9 (report D206): one expression changes the same variable twice. VM against the native backend.

usage: n9_fuzz.py --seed N --count K --out DIR [--ymm build/release/ymm]
then:  scripts/transpile_check.py --ymm build/release/ymm --strict --native -j 2 DIR

In the VM an in-place method (`s.upper()`, `y.sort()`) returns the receiver itself, so every use of the variable inside one expression shows the last value.
Every program puts two (or three) such calls on one receiver (a variable, a parameter, a field, an element, a list, a dict, a set) into the places an
operand can sit (arguments, operators, literals, f-strings, comparisons, calls, `?:`, `and`/`or`). The native backend must print the same or refuse
the program (a program it refuses is renamed `.rejected` and counted; the refusal must name the reason)."""
import argparse, os, random, subprocess, sys

STR_CALLS = ['{R}.upper()', '{R}.lower()', '{R}.capitalize()', '{R}.swapcase()', '{R}.title()', '{R}.strip()', '{R}.replace("a", "xy")', '{R}.zfill(4)', '{R}.ljust(5)',
             '{R}.upper().lower()', '{R}.lower().capitalize()', '{R}.remove_prefix("a")', '{R}.repeat(2)', '{R}.trim()', '{R}.upper(false)', '{R}.lower(true)']
LIST_CALLS = ['{R}.sort()', '{R}.reverse()', '{R}.unique()', '{R}.sort(true)']
# contexts: {A} {B} {C} are calls on the receiver {R}; `$` marks the kind they apply to (s = str, l = list[int])
STR_CTX = [
    'println("k", {A}, {B})', 'println("k", two({A}, {B}))', 'println("k", [{A}, {B}])', 'println("k", {A} + {B})', 'println("k", f"{{{A}}} {{{B}}}")',
    'println("k", ({A}, {B}))', 'println("k", {A} + "x" + {B})', 'println("k", id({A}), id({B}))', 'println("k", {R}, {A})', 'println("k", {A}, {R})',
    'println("k", {A} === {B}, {A} !== {B})', 'println("k", {{"a": {A}, "b": {B}}})', 'println("k", length({A}) + length({B}), {A})', 'let q: str = {A} + {B}\n   println("k", q)',
    'println("k", f"{{{A}:>6}} {{{B}:>6}}")', 'println("k", string({A}), string({B}))', 'println("k", {A} + {B} + {C})', 'println("k", [{A}] + [{B}])',
    'println("k", {A}.split("x"), {B})', 'println("k", ({A} if true else "z"), {B})', 'println("k", {A} or {B})', 'println("k", {A}, {B}, {C})',
    'println("k", two({A}, {B}) + {C})', 'println("k", f"{{{A}}}{{{B}}}{{{C}}}")', 'println("k", {A} + two({B}, {C}))', 'println("k", {A}[0:1] + {B})',
    'println("k", {A}, length({B}))', 'println("k", length({A}), {B})', 'let t := ({A}, {B})\n   println("k", t)', 'let l: list[str] = [{A}, {B}]\n   println("k", l)',
    'println("k", {A} * 2, {B})', 'println("k", {A} is in ["AB"], {B})', 'println("k", {A} < {B}, {B})',
]
LIST_CTX = [
    'println("k", {A}, {B})', 'println("k", [{A}, {B}])', 'println("k", ({A}, {B}))', 'println("k", {R}, {A})', 'println("k", {A}, {R})', 'println("k", {A} + {B})', 'println("k", {A} === {B})',
    'println("k", {A}, {B}, {C})', 'println("k", twol({A}, {B}))', 'println("k", length({A}) + length({B}), {A})', 'println("k", f"{{{A}}} {{{B}}}")',
]


def program(rng, n):
    out = ["#mode=strict", "define class Box: {", "   #public:", "      define function __construct__(s: str) -> object: { let self.s: str = s let self.xs: list[int] = [3, 1, 2] }",
           "   #protected:", "   #private:", "}",
           "define function two(const a: str, const b: str) -> str: { return a + \"|\" + b }", "define function twol(const a: list[int], const b: list[int]) -> str: { return string(a) + \"|\" + string(b) }",
           "define function id(const a: str) -> str: { return a }"]
    kinds = [("v", "s", "str"), ("p", "s", "str"), ("l", "y", "list"), ("lf", "b.xs", "list"), ("le", "ys[0]", "list")]
    body = []
    for i in range(n):
        kind, R, ty = rng.choice(kinds)
        calls = STR_CALLS if ty == "str" else LIST_CALLS
        ctx = rng.choice(STR_CTX if ty == "str" else LIST_CTX)
        mk = lambda: rng.choice(calls).replace("{R}", R)
        stmt = ctx.format(A=mk(), B=mk(), C=mk(), R=R).replace('"k"', f'"k{i}"')
        reset = {"str": f'{R} = "aB"', "list": f"{R} = [3, 1, 2, 3]"}[ty]
        if kind == "e":
            reset = 'xs[0] = "aB"'
        if kind == "le":
            reset = "ys[0] = [3, 1, 2, 3]"
        pre = "   let s: str = \"aB\"\n   let b := Box(\"aB\")\n   let xs: list[str] = [\"aB\", \"cD\"]\n   let y: list[int] = [3, 1, 2, 3]\n   let ys: list[list[int]] = [[3, 1, 2, 3]]\n"
        body.append(f"define function t{i}() -> None: {{\n{pre}   {reset}\n   {stmt}\n}}")
        body.append(f"define function p{i}(s: str) -> None: {{\n   let b := Box(\"aB\")\n   let xs: list[str] = [\"aB\", \"cD\"]\n   let y: list[int] = [3, 1, 2, 3]\n   let ys: list[list[int]] = [[3, 1, 2, 3]]\n   {stmt}\n}}" if kind == "p" else "")
    out += [b for b in body if b]
    out.append("define function main() -> None: {")
    for i in range(n):
        out.append(f'   try: {{ t{i}() }} catch Error as e do: {{ println("E", e.message) }}')
    out.append("}")
    return "\n".join(out) + "\n"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--count", type=int, default=10)
    ap.add_argument("--out", required=True)
    ap.add_argument("--calls", type=int, default=12)
    ap.add_argument("--ymm", default="build/release/ymm")
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)
    rng = random.Random(a.seed)
    refused = 0
    for i in range(a.count):
        path = os.path.join(a.out, f"n9_alias_{a.seed}_{i}.ymm")
        open(path, "w").write(program(rng, a.calls))
        r = subprocess.run([a.ymm, "--emit-cpp", "--strict-report", path, "-o", os.devnull], capture_output=True, text=True)
        rep = [l for l in (r.stdout + r.stderr).splitlines() if l.startswith("strict-native") or l.startswith("error")]
        if "strict-native: yes" not in rep:
            print(path, "REJECTED:", rep[:3])
            os.rename(path, path + ".rejected")
            refused += 1
    print(f"{a.count} programs, {refused} refused")


main()
