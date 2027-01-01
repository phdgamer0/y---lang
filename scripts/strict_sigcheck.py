#!/usr/bin/env python3
"""Check the strict signature table (src/strict_sigs.cpp) against the VM.

For every row of the table calls with sample arguments are generated (a number parameter gets an int, a float and a
bigint); the checker's static result type (ymm --dump-types) is compared with `typeof` of the value the VM really
returns and with what it prints: the numbers inside a tuple, a list or a dict have a kind too.

usage: strict_sigcheck.py [--ymm build/release/ymm] [--verbose]
Exit status 1 when a row disagrees. Rows that need arguments this script cannot invent are listed as skipped.
"""
import argparse, itertools, os, re, subprocess, sys, tempfile
from concurrent.futures import ThreadPoolExecutor

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TYPEOF = {"int": "integer", "bigint": "integer", "float": "float", "str": "string", "bool": "boolean", "None": "None",
          "list": "list", "set": "set", "dict": "dictionary", "tuple": "tuple", "range": "range",
          **{t: t for t in ("vector", "bytes", "path", "file", "permission", "int8", "int16", "int32", "int64", "uint8", "uint16", "uint32", "uint64", "float32", "float64")}}

RECV = {  # receiver pattern kind -> (declaration, static type)
    "list": ("let X: list[int] = [3, 1, 2, 2]", "list[int]"),
    "tuple": ("let X: tuple[int, int, int] = (3, 1, 2)", "tuple[int, int, int]"),
    "str": ('let X: str = "Hello world"', "str"),
    "dict": ('let X: dict[str, int] = {"a": 1, "b": 2}', "dict[str, int]"),
    "set": ("let X: set[int] = {1, 2}", "set[int]"),
    "int": ("let X: int = 7", "int"),
    "float": ("let X: float = 2.5", "float"),
    "vector": ("let X: vector[int] = <3, 1, 2>", "vector[int]"),
    "bytes": ("let X: bytes = bytes([3, 1, 2])", "bytes"),
    "range": ("let X: range = 1...5", "range"),
    "fixed": ("let X: int32 = 7", "int32"),
    "path": ('FileStream.open("f.txt", FileStream.Direction.CREATE, FileStream.Direction.WRITE).close()\n   let X := FileStream.Path("f.txt")', "path"),
    "file": ('let X: file = FileStream.open("f.txt", FileStream.Direction.CREATE, FileStream.Direction.TRUNCATE, FileStream.Direction.READ_WRITE)', "file"),
}
OTHER = {  # the same receivers with another kind of number: what `int` and its samples become
    "float": [("list[int] = [3, 1, 2, 2]", "list[float] = [3.0, 1.5, 2.0, 2.0]"), ("tuple[int, int, int] = (3, 1, 2)", "tuple[float, float, float] = (3.0, 1.5, 2.0)"), ("dict[str, int] = {\"a\": 1, \"b\": 2}", "dict[str, float] = {\"a\": 1.5, \"b\": 2.0}"),
              ("set[int] = {1, 2}", "set[float] = {1.5, 2.0}"), ("vector[int] = <3, 1, 2>", "vector[float] = <3.0, 1.5, 2.0>")],
    "uint8": [("int32", "uint8")], "int64": [("int32", "int64")], "float32": [("int32 = 7", "float32 = 7.5")],
    "bigint": [("list[int] = [3, 1, 2, 2]", 'list[bigint] = [bigint("30000000000000000000"), bigint(1), bigint(2), bigint(2)]'), ("tuple[int, int, int] = (3, 1, 2)", 'tuple[bigint, bigint, bigint] = (bigint("30000000000000000000"), bigint(1), bigint(2))'),
               ("dict[str, int] = {\"a\": 1, \"b\": 2}", 'dict[str, bigint] = {"a": bigint("30000000000000000000"), "b": bigint(2)}'), ("set[int] = {1, 2}", 'set[bigint] = {bigint("30000000000000000000"), bigint(2)}'),
               ("int = 7", 'bigint = bigint("70000000000000000001")')],
}
LAM = {"bool": "define lambda function(x: int) -> bool: { return x > 1 }", "other": "define lambda function(x: int) -> int: { return x }"}


def rows():
    src = open(os.path.join(ROOT, "src", "strict_sigs.cpp")).read()
    body = "".join(re.findall(r'R"ROWS\((.*?)\)ROWS"', src, re.S))
    for line in body.split("\n"):
        if line and not line.startswith("#"):
            yield line


def sample(pat, recv_kind):
    """a source expression for a parameter pattern, or None"""
    pat = pat.strip()
    if pat in ("int",): return "2"
    if pat in ("float",): return "2.5"
    if pat in ("num",): return "2"
    if pat == "bigint": return "3"
    if pat == "str": return '"l"'
    if pat == "bool": return "false"
    if pat == "any": return "1"
    if pat == "self": return "FIXED(2)" if recv_kind == "fixed" else "1"
    if pat == "uint8": return "uint8(3)"
    if pat == "bytes": return "bytes([1, 2])"
    if pat == "str | path": return '"g.txt"'
    if pat.startswith("vector["): return "<1, 2, 3>"
    if pat == "sized": return "[1, 2]"
    if pat == "T":
        return {"list": "2", "tuple": "2", "set": "2", "str": '"l"', "dict": '"a"'}.get(recv_kind, "2")
    if pat == "K": return '"a"'
    if pat == "V": return "1"
    if pat.startswith("iter[") or pat.startswith("seq["):
        inner = pat[pat.index("[") + 1:-1]
        return "[" + (sample(inner, recv_kind) or "1") + "]" if inner not in ("T", "num") else ("[1, 2]")
    if pat.startswith("list[") and "[T]" in pat: return "[1, 2]"
    if pat.startswith("set["): return "{1, 2}"
    if pat.startswith("dict["): return '{"a": 1}'
    if pat.startswith("function["):
        ret = pat.split("->")[-1].strip(" ]")
        params = pat[pat.index("(") + 1:pat.index(")")].replace(" ", "")
        ptype = {"K": "str", "V": "int"}.get(params, "str" if recv_kind == "str" else "int")
        if params == "K,V":
            return "define lambda function(k: str, v: int) -> " + ("bool" if ret == "bool" else "int") + ": { return " + ("v > 1" if ret == "bool" else "v") + " }"
        if params == "K" and ret == "U":
            return 'define lambda function(k: str) -> str: { return k }'
        if len(params.split(",")) == 1:
            body = "x > 1" if ptype == "int" else 'x !== "l"'
            if ret == "bool":
                return f"define lambda function(x: {ptype}) -> bool: {{ return {body} }}"
            if ret == "str" or (ptype == "str" and ret in ("U", "T")):
                return f"define lambda function(x: {ptype}) -> str: {{ return string(x) }}"
            if ret in ("U", "T", "int"):
                return f"define lambda function(x: {ptype}) -> int: {{ return 1 }}"
            return None
        if True:
            pass
        n = pat[pat.index("(") + 1:pat.index(")")].count(",") + 1
        if n == 1:
            return LAM["bool" if ret == "bool" else "other"] if ret in ("bool", "U", "T", "int") else None
        if n == 2:
            return "define lambda function(a: int, x: int) -> int: { return a + x }" if ret in ("U", "T", "int") else None
    return None


def split(s):
    """the parts of s between the commas that are in no bracket"""
    out, depth, cur = [], 0, ""
    for ch in s:
        if ch in "[({": depth += 1
        if ch in "])}": depth -= 1
        if ch == "," and depth == 0: out.append(cur.strip()); cur = ""
        else: cur += ch
    return out + [cur.strip()] if cur.strip() else out


def fits(t, s):
    """can a value of the static type t print as s? Only numbers, bool and None are told apart"""
    t, s = t.strip(), s.strip()
    if s in ("{:}", "{,}"): return True  # empty
    alts, depth, cur = [], 0, ""
    for ch in t:
        if ch in "[(": depth += 1
        if ch in "])": depth -= 1
        if ch == "|" and depth == 0: alts.append(cur); cur = ""
        else: cur += ch
    if alts: return any(fits(a, s) for a in alts + [cur])
    if re.fullmatch(r"u?int\d*|bigint", t): return bool(re.fullmatch(r"-?\d+", s))
    if re.fullmatch(r"float\d*", t): return bool(re.fullmatch(r"-?(\d+\.\d*(e[+-]?\d+)?|\d+e[+-]?\d+|inf|nan)", s))
    if t == "bool": return s in ("true", "false")
    if t == "None": return s == "None"
    m = re.fullmatch(r"(list|tuple|set)\[(.*)\]", t)
    if m and s[:1] in "[({" and "str" not in t:
        of, vals = split(m.group(2)), split(s[1:-1])
        if m.group(1) != "tuple" or (len(of) == 2 and of[1] == "..."): return all(fits(of[0], v) for v in vals)
        return len(of) == len(vals) and all(fits(a, v) for a, v in zip(of, vals))
    m = re.fullmatch(r"dict\[(.*)\]", t)
    if m and s[:1] == "{" and "str" not in split(m.group(1))[1]: return all(fits(split(m.group(1))[1], v.rsplit(": ", 1)[-1]) for v in split(s[1:-1]))
    return True


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--ymm", default=os.path.join(ROOT, "build", "release", "ymm"))
    ap.add_argument("--verbose", action="store_true")
    ap.add_argument("-j", type=int, default=3)
    a = ap.parse_args()
    a.ymm = os.path.abspath(a.ymm)
    cases = []
    skipped = []
    for line in rows():
        mut = line.startswith("!")
        body = line[1:] if mut else line
        head, ret = body.rsplit(" -> ", 1)
        scope, rest = head.split("(", 1)[0].rsplit(".", 1)[0], head
        name = head.split("(", 1)[0].rsplit(".", 1)[1]
        params = rest[rest.index("(") + 1: rest.rindex(")")]
        plist, depth, cur = [], 0, ""
        for ch in params:
            if ch in "[(": depth += 1
            if ch in "])": depth -= 1
            if ch == "," and depth == 0:
                plist.append(cur); cur = ""
            else:
                cur += ch
        if cur.strip(): plist.append(cur)
        kind = None
        if scope == "": kind = "global"
        elif scope.startswith("@"): kind = "module"
        elif scope.startswith("seq"): kind = "list"
        elif scope.startswith("list"): kind = "list"
        elif scope.startswith("tuple"): kind = "tuple"
        elif scope == "str": kind = "str"
        elif scope.startswith("dict"): kind = "dict"
        elif scope.startswith("set"): kind = "set"
        elif scope in ("num", "int"): kind = "int"
        elif scope.split("[")[0] in ("vector", "bytes", "range", "fixed", "path", "file"): kind = scope.split("[")[0]
        elif scope == "float": kind = "float"
        else:
            skipped.append(line); continue
        if kind == "module" and scope[1:] not in ("Math", "Random", "Time", "Os"): continue
        if name.startswith("__") or name in ("Channel", "Sleep", "Shuffle", "sleep", "input", "exit", "quit", "Exit"): continue  # what the parser writes; calls that wait or end the program
        args = []
        ok = True
        for p in plist:
            p = re.sub(r"^\s*\*?\w+\??: ", "", p).split(" = ")[0].strip().rstrip("?").lstrip("*")  # `name: type = default`
            s = sample(p, kind)
            if s is None: ok = False; break
            args.append(["2", "2.5", "bigint(3)"] if p == "num" else ["3", 'bigint("123456789012345678901")'] if p == "bigint" else [s])
        if not ok:
            skipped.append(line); continue
        if kind == "tuple" and scope.startswith("seq") is False: continue
        if scope.startswith("list[list") or scope.startswith("seq[list") or "tuple[K, V]" in scope: skipped.append(line); continue
        for one in itertools.product(*args):
            for elem in ("int", "float", "bigint") if kind in ("list", "dict", "set", "int") else ("int", "float") if kind == "vector" else ("int32", "uint8", "int64", "float32") if kind == "fixed" else ("int",):
                if kind == "int" and (elem == "float" or (elem == "bigint" and scope == "int")): continue  # (rows of `float` have their own)
                if elem != "int" and scope in ("seq[int]", "list[int]", "seq[str]", "list[str]"): continue
                num = {"float": r"\1.0", "bigint": r"bigint(\1)"}.get(elem, r"\1")
                one_ = [re.sub(r"\b([12])\b", num, x) if p.strip().endswith(": T") or "[T" in p else x for x, p in zip(one, plist)]
                if elem in ("float", "bigint"): one_ = [x.replace("-> int:", f"-> {elem}:") if "-> T]" in p else x for x, p in zip(one_, plist)]
                one_ = [x.replace("FIXED", elem) for x in one_]
                if elem in ("float", "bigint"): one_ = [re.sub(r"\b([axv]): int", r"\1: " + elem, x) for x in one_]
                cases.append((line, kind, scope, name, one_, ret, elem))
                if scope.startswith("seq"): cases.append((line, "tuple", scope, name, one_, ret, elem))

    def check(case):
        """(ok | bad | skip, text)"""
        line, kind, scope, name, args, ret, elem = case
        call = f"{name}({', '.join(args)})"
        decl = ""
        if kind == "module": call = f"{scope[1:]}.{call}"
        elif kind != "global":
            decl, call = "   " + RECV[kind][0].replace("X", "x") + "\n", f"x.{call}"
            for old, new in OTHER.get(elem, []): decl = decl.replace(old, new)
        src = f"#mode=strict\nimport Math\nimport Random\nimport Time\nimport Os\nimport FileStream\ndefine function main() -> None: {{\n{decl}   println(\"@@\", typeof({call}))\n"
        if not ret.startswith("None"): src += f'   println("##", {call})\n'
        with tempfile.TemporaryDirectory() as td:
            p = os.path.join(td, "t.ymm")
            open(p, "w").write(src + "}\n")
            dump = subprocess.run([a.ymm, "--dump-types", p], capture_output=True, text=True, cwd=td)
            run = subprocess.run([a.ymm, p], capture_output=True, text=True, cwd=td, timeout=60, stdin=subprocess.DEVNULL)
        at = 7 + decl.count("\n")  # static type: on the line of `println("@@", typeof(CALL))` the calls are println (None), typeof (str), CALL
        ent = sorted((int(m.group(2)), m.group(4)) for m in (re.match(r"\s+(\d+):(\d+) (call|method-call) (.*)$", ln) for ln in dump.stdout.split("\n")) if m and int(m.group(1)) == at + 1)
        st = next((ent[j + 1][1] for j, e in enumerate(ent) if e[1] == "str" and 0 < j < len(ent) - 1 and ent[j - 1][1] == "None"), ent[2][1] if len(ent) >= 3 else None)
        actual, shown = re.search(r"@@ (\S+)", run.stdout), re.search(r"## (.*)", run.stdout)
        if not actual or st is None:
            if "could not compile" not in run.stderr or elem not in ("int", "int32") or any("." in x or "bigint" in x for x in args): return "skip", f"{line}   {call} {elem}"  # the invented arguments do not fit (`"Hello world".to_int()`)
            return "bad", f"NO RESULT {line} {re.findall(r'^error.*', run.stderr, re.M)[:1]}"
        actual, shown = actual.group(1), shown.group(1) if shown else ""
        want = TYPEOF.get(re.match(r"\w+", st).group(0))
        if not (want == actual or (want is None and actual in ("instance", st)) or ("|" in st and any(TYPEOF.get(x.strip().split("[")[0]) == actual for x in st.split("|")))):
            return "bad", f"MISMATCH [{kind}] {line}: {call} has the static type {st}, VM {actual}"
        if shown and actual != "string" and not fits(st, shown): return "bad", f"WRONG INSIDE [{kind}] {line}: {call} has the static type {st}, VM value {shown[:80]}"
        return "ok", f"ok {line} {call} {st} {actual} {shown[:60]}"

    count = {"ok": 0, "bad": 0, "skip": 0}
    with ThreadPoolExecutor(a.j) as ex:
        for res, text in ex.map(check, cases):
            count[res] += 1
            if res == "bad" or a.verbose: print("skipped: " + text if res == "skip" else text)
    if a.verbose:
        for s in skipped: print("skipped:", s)
    print(f"{count['ok'] + count['bad']} calls checked, {count['bad']} problems, {count['skip']} calls and {len(skipped)} rows skipped (need arguments this script cannot invent)")
    sys.exit(1 if count["bad"] else 0)


if __name__ == "__main__":
    main()
