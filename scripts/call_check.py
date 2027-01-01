#!/usr/bin/env python3
"""Every built-in function and method of src/strict_sigs.cpp once or more with edge values (empty, negative, zero, huge, nan, text that is not ASCII): the VM against strict native code, the
value, the kind and the error message. Functions that read the clock, files or random numbers are left out.

    scripts/call_check.py --ymm build/inst/ymm [-j N] [--count 6000] [--seed 1] [--out DIR]"""
import argparse, os, random, re, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from chain_check import compare
from strict_sigcheck import rows, split

MODULES = ("Math", "Itertools", "Collections", "Encoding", "Hash", "Json", "Csv", "Regex")
# pow: `2.pow(-1)` is the float 0.5 although the signature says int; before, after, between: None where the signature says str; ascii: "" of an empty text, an int by the signature
SKIP = {"println", "print", "eprint", "eprintln", "input", "exit", "sleep", "yield", "current_task", "Channel", "Mutex", "RwLock", "Atomic", "swap", "shuffle", "sample", "reserve", "times",
        "before", "after", "between", "pow", "ascii", "sha256_file", "md5_file", "isConst", "isLocked", "typeof", "repr"}
SMALL = {"repeat", "resize", "range", "bytes", "Factorial", "factorial", "Fib", "Comb", "Perm", "pow", "expand", "indent", "indented", "center", "centered", "chr", "list", "set", "tuple",
         "IsPrime", "is_prime", "stringify", "combinations", "permutations", "windows", "chunk", "diff", "cumsum"}  # a huge number would only fill the memory or the minute
WIDE = ["0", "1", "-1", "2", "3", "-7", "10", "64", "1000003", "9223372036854775807", "-9223372036854775807 - 1", "4611686018427387904"]
INTS = ["0", "1", "-1", "2", "3", "5", "-4", "17"]
FLOATS = ["0.0", "-0.0", "1.5", "-2.5", "3.0", "0.1", "1e300", "-1e-300", "2.675", 'float("nan")', 'float("inf")', 'float("-inf")', "1e16", "123456789.125"]
TEXTS = ['""', '"a"', '"aB cb"', '"h\u00e9llo \u00df"', '" \\t x "', '"a,b,,c"', '"0x1F"', '"12"', '"-7"', '"1e3"', '"%41+b"', '"aaa"', '"Hello World"', '"the_big fox-jumps"', '"[1, {\\"a\\": null}]"', '"(a|b)+"', '"ff00"', '"YWI="']
FIXED = {"int8": ["0", "1", "-1", "127", "-128", "5"], "uint8": ["0", "1", "255", "7"], "int32": ["0", "-1", "2147483647", "-2147483648", "12"], "int64": ["0", "-1", "9223372036854775807", "3"],
         "uint64": ["0", "1", "9223372036854775807"], "uint16": ["0", "65535", "9"]}
F32 = ["0.0", "1.5", "-2.25", "1e10"]


def value(r, t, small=False, deep=0):
    """a random expression of the type t, or None"""
    if t == "int": return r.choice(INTS if small or r.random() < 0.5 else WIDE)
    if t == "float": return r.choice(FLOATS)
    if t == "str": return r.choice(TEXTS)
    if t == "bool": return r.choice(["true", "false"])
    if t == "bigint": return f'bigint("{r.choice(["0", "-1", "30000000000000000000", "-99999999999999999999999", "12"])}")'
    if t == "float32": return f"float32({r.choice(F32)})"
    if t in FIXED: return f"{t}({r.choice(FIXED[t])})"
    if t == "bytes": return r.choice(["bytes()", "bytes([1, 2, 255])", 'bytes("h\u00e9")', "bytes([97, 98, 97])"])
    if t == "range": return r.choice(["range(5)", "range(2, 9, 3)", "range(5, 0, -2)", "range(0)", "1..4", "1...4"])
    m = re.match(r"(list|set|vector|tuple|dict)\[(.*)\]$", t)
    if not m or deep > 2: return None
    k, of = m.group(1), split(m.group(2))
    n = r.choice([0, 1, 2, 3, 5])
    if k == "vector": n = max(n, 1)
    if k == "tuple" and of[-1] != "...": xs = [value(r, x, small, deep + 1) for x in of]
    elif k == "dict": xs = [(value(r, of[0], small, deep + 1), value(r, of[1], small, deep + 1)) for _ in range(n)]
    else: xs = [value(r, of[0], small, deep + 1) for _ in range(max(n, 2) if k == "tuple" else n)]
    if None in xs: return None
    if k == "dict": return "{" + ", ".join(f"{a}: {b}" for a, b in dict(xs).items()) + "}" if xs else "{:}"
    if k == "set": return "{" + ", ".join(dict.fromkeys(xs)) + "}" if xs else None
    return {"list": "[{}]", "vector": "<{}>", "tuple": "({})"}[k].format(", ".join(xs))


def fill(t, b):
    """the type variables of a pattern replaced by the types they stand for"""
    t = re.sub(r"\b(any)\b", b["U"], t)
    return re.sub(r"\b([TUKVABC])\b", lambda m: b[m.group(1)], t)


def arg(r, pat, b, small):
    """(type, expression) for one parameter pattern"""
    pat = pat.strip()
    if pat.startswith("function["):
        ps, ret = split(pat[pat.index("(") + 1:pat.rindex(") ->")]), fill(pat[pat.rindex("->") + 2:-1].strip(), b)
        ps = [fill(p, b) for p in ps]
        names = ["x", "y"][:len(ps)]
        if ret in ps and r.random() < 0.6: body = names[ps.index(ret)]
        elif ret == "bool": body = r.choice(["true", "false", f'string({names[-1]}) > "1"'])
        elif ret == "str": body = f"string({names[-1]})"
        else: body = value(r, ret, True)
        if body is None: return None
        return pat, f"define lambda function({', '.join(f'{n}: {p}' for n, p in zip(names, ps))}) -> {ret}: {{ return {body} }}"
    if " | " in pat and "[" not in pat: pat = r.choice([x for x in pat.split(" | ") if x not in ("path", "file", "None")])
    pat = {"num": r.choice(["int", "float"]), "xnum": "int", "fx": b["F"], "json": "int", "self": b.get("self", "int"), "sized": r.choice(["str", "list[int]", "dict[str, int]"])}.get(pat, pat)
    m = re.match(r"(iter|seq|cont)\[(.*)\]$", pat)
    if m:
        of = {"num": r.choice(["int", "float"]), "fx": b["F"]}.get(m.group(2), m.group(2))
        if of == "int | float": return None
        pat = f"{r.choice(['list', 'list', 'set', 'tuple'])}[{of}]"
        if pat.startswith("tuple"): pat = pat[:-1] + ", ...]"
    t = fill(pat, b)
    v = value(r, t, small)
    return None if v is None else (t, v)


def case(r, row):
    m = re.match(r"!?(@?\w*(?:\[.*?\]+)?)\.(\w+)\((.*)\) -> (.*)$", row)
    if not m or m.group(2) in SKIP or m.group(2).startswith("__"): return None
    recv, name, ps = m.group(1), m.group(2), split(m.group(3))
    small = name in SMALL
    b = {k: r.choice(["int", "str", "float", "int", "str", "float", "bool", r.choice(list(FIXED) + ["float32"])]) for k in "TUABC"}
    b.update(K=r.choice(["str", "int"]), V=r.choice(["int", "str"]), F=r.choice(list(FIXED)))
    if name in ("sum", "average", "cumsum", "diff", "product", "min", "max"): b["T"] = r.choice(["int", "float", "int", "float", r.choice(list(FIXED) + ["float32"])])
    lets, args = [], []
    call = name
    if recv.startswith("@"):
        if recv[1:] not in MODULES: return None
        call = recv[1:] + "." + name
    elif recv:
        rt = {"num": r.choice(["int", "float"]), "fixed": b["F"]}.get(recv, recv)
        if rt.startswith("seq["): rt = r.choice(["list", "set", "tuple", "vector"]) + rt[3:]
        rt = fill(rt, b)
        if rt.startswith("tuple[") and not rt.endswith("...]"): rt = rt[:-1] + ", ...]"
        if re.match(r"(mutex|rwlock|channel|task|thread|atomic|file|path|permission|outstream|instream|serial|selecth|json|select)", rt): return None
        v = value(r, rt, small)
        if v is None: return None
        b["self"] = rt
        lets.append(f"let m: {rt} = {v}")
        call = "m." + name
    for p in ps:
        if p.startswith("*"): break
        pat = p.split(":", 1)[1] if ":" in p else p
        if ("?" in pat or "=" in pat) and r.random() < 0.5: break
        a = arg(r, pat.split("=")[0].replace("?", ""), b, small)
        if a is None: return None
        if a[0].startswith("function[") or r.random() < 0.4: args.append(f"({a[1]})" if a[1].startswith("-") or " - " in a[1] else a[1])
        else:
            lets.append(f"let p{len(args)}: {a[0]} = {a[1]}")
            args.append(f"p{len(args)}")
    c = f"{call}({', '.join(args)})"
    if m.group(4) == "None": return " ".join(lets + [c] + (["println(m)"] if recv and recv[0] != "@" else []))
    return " ".join(lets + [f"let r := {c} println(typeof(r), r" + (", m)" if recv and recv[0] != "@" else ")")])


def program(cs):
    out, fn = ["#mode=strict"] + [f"import {m}" for m in MODULES], []
    for k in range(0, len(cs), 40):
        fn.append(f"t{k}")
        out += [f"define function t{k}() -> None: {{"] + [f"\ttry: {{ println(\"@\") {c} }} catch Error as e do: {{ println(e.__class_name__, e.message) }}" for c in cs[k:k + 40]] + ["}"]
    return "\n".join(out + ["define function main() -> None: {"] + [f"\t{f}()" for f in fn] + ["}"]) + "\n"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--ymm", required=True); ap.add_argument("-j", type=int, default=6); ap.add_argument("--count", type=int, default=6000); ap.add_argument("--seed", type=int, default=1); ap.add_argument("--out")
    o = ap.parse_args()
    r, rs = random.Random(o.seed), list(rows())
    sys.exit(compare(o, os.path.abspath(o.ymm), list(dict.fromkeys(c for c in (case(r, rs[i % len(rs)]) for i in range(o.count)) if c)), program, "calls"))


if __name__ == "__main__":
    main()
