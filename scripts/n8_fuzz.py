#!/usr/bin/env python3
"""N8 (report D204): VM against the native backend on the built-in methods of str / list / dict / set.

usage: n8_fuzz.py --seed N --count K --out DIR [--kind str|list|dict|set|all]
then:  scripts/transpile_check.py --ymm build/release/ymm --strict -j 3 DIR   (VM output == native output, errors included)

Every program calls many methods with random receivers and arguments; each call sits in its own try, an error prints its message, line and column."""
import argparse, os, random, subprocess, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

STRS = ["", "a", "abc", "hello world", "  pad  ", "\\t tab\\n", "A,B,,C", "x--y--z", "héllo", "ÄÖ ü", "12", "-3.5", "+7", "1.2.3", "Hello World", "aaa", "a b  c d", "line1\\nline2\\r\\nline3\\n", "CamelCaseWord", "ABC", "abc123", "   ", ".", "--", "éé", "\\\\n"]
SEPS = ["", " ", ",", "--", "a", "l", "é", "xyz", "  "]
INTS = [-5, -3, -1, 0, 1, 2, 3, 5, 8, 20, 100, -100]


def lit(s):
    return '"' + s + '"'


class Gen:
    def __init__(self, rng):
        self.r = rng

    def S(self):
        return lit(self.r.choice(STRS if self.r.random() < 0.6 else SEPS))

    def I(self):
        v = self.r.choice(INTS)
        return f"({v})" if v < 0 else str(v)

    def B(self):
        return self.r.choice(["true", "false"])

    def fill(self):
        return lit(self.r.choice([" ", "*", "0", "", "ab", "é"]))

    # method -> list of argument generators (a tuple per shape); result type 'x' = any printable
    def str_calls(self):
        g = self
        shapes = [
            ("upper", [()]), ("lower", [()]), ("capitalize", [()]), ("casefold", [()]), ("title", [()]), ("swapcase", [()]),
            ("upper", [(g.B,)]), ("lower", [(g.B,)]), ("capitalize", [(g.B,)]), ("casefold", [(g.B,)]),
            ("strip", [(), (g.S,), (g.S, g.B)]), ("lstrip", [(), (g.S,), (g.S, g.B)]), ("rstrip", [(), (g.S,), (g.S, g.B)]),
            ("stripped", [(), (g.S,)]), ("uppered", [()]), ("lowered", [()]), ("trimmed", [(), (g.S,)]), ("replaced", [(g.S, g.S)]), ("ljusted", [(g.I,), (g.I, g.fill)]), ("titled", [()]),
            ("trim", [(), (g.S,)]), ("trim_left", [(), (g.S,)]), ("trim_right", [(), (g.S,)]),
            ("split", [(), (g.S,)]), ("lines", [()]), ("words", [()]), ("chars", [(), (g.I,), (g.I, g.I)]),
            ("find", [(g.S,), (g.S, g.I)]), ("rfind", [(g.S,)]), ("index", [(g.S,)]), ("count", [(g.S,), (g.S, g.I, g.I)]),
            ("startswith", [(g.S,)]), ("starts_with", [(g.S,)]), ("endswith", [(g.S,)]), ("ends_with", [(g.S,)]), ("contains", [(g.S,)]),
            ("isalpha", [()]), ("is_alpha", [()]), ("isalnum", [()]), ("is_alnum", [()]), ("isdigit", [()]), ("is_digit", [()]), ("isspace", [()]), ("is_space", [()]),
            ("isupper", [()]), ("is_upper", [()]), ("islower", [()]), ("is_lower", [()]), ("isdecimal", [()]), ("isnumeric", [()]), ("is_numeric", [()]),
            ("partition", [(g.S,)]), ("rpartition", [(g.S,)]),
            ("ljust", [(g.I,), (g.I, g.fill), (g.I, g.fill, g.B)]), ("rjust", [(g.I,), (g.I, g.fill), (g.I, g.fill, g.B)]),
            ("center", [(g.I,), (g.I, g.fill), (g.I, g.fill, g.B)]),
            ("pad_left", [(g.I,), (g.I, g.fill)]), ("pad_right", [(g.I,), (g.I, g.fill)]), ("zfill", [(g.I,)]), ("repeat", [(g.I,)]),
            ("replace", [(g.S, g.S)]), ("replace_first", [(g.S, g.S)]), ("replace_last", [(g.S, g.S)]),
            ("remove_prefix", [(g.S,)]), ("remove_suffix", [(g.S,)]),
        ]
        return shapes

    def args(self, shape):
        return ", ".join(f() for f in shape)


def str_program(rng, n):
    g = Gen(rng)
    shapes = g.str_calls()
    out = ["#mode=strict", "define function f(s: str) -> None: {"]
    for _ in range(n):
        name, ss = rng.choice(shapes)
        shape = rng.choice(ss)
        a = g.args(shape)
        recv = f"x.{name}({a})"
        out.append(f'   try: {{ let x: str = s println("{name}", {recv}, x) }} catch Error as e do: {{ println("E", e.message, e.line, e.col) }}')
    out.append("}")
    out.append("define function main() -> None: {")
    for s in rng.sample(STRS, 8):
        out.append(f"   f({lit(s)})")
    out.append("}")
    return "\n".join(out) + "\n"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--count", type=int, default=10)
    ap.add_argument("--out", required=True)
    ap.add_argument("--kind", default="all")
    ap.add_argument("--calls", type=int, default=60)
    ap.add_argument("--ymm", default="build/release/ymm")
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)
    rng = random.Random(a.seed)
    kinds = ["str", "list", "dict", "set"] if a.kind == "all" else [a.kind]
    for i in range(a.count):
        for k in kinds:
            gen = {"str": str_program}.get(k)
            if gen is None:
                try:
                    from n8_fuzz_more import PROGRAMS
                    gen = PROGRAMS.get(k)
                except ImportError:
                    gen = None
            if gen is None:
                continue
            path = os.path.join(a.out, f"n8_{k}_{a.seed}_{i}.ymm")
            open(path, "w").write(gen(rng, a.calls))
            r = subprocess.run([a.ymm, "--emit-cpp", "--strict-report", path, "-o", os.devnull], capture_output=True, text=True)
            rep = [l for l in (r.stdout + r.stderr).splitlines() if l.startswith("strict-native") or l.startswith("error")]
            if "strict-native: yes" not in rep:
                print(path, "REJECTED:", rep[:3])
                os.rename(path, path + ".rejected")


main()
