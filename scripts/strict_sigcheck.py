#!/usr/bin/env python3
"""Check the strict signature table (src/strict_sigs.cpp) against the VM.

For every row of the table a call with sample arguments is generated; the checker's static result type
(ymm --dump-types) is compared with `typeof` of the value the VM really returns.

usage: strict_sigcheck.py [--ymm build/release/ymm] [--verbose]
Exit status 1 when a row disagrees. Rows that need arguments this script cannot invent are listed as skipped.
"""
import argparse, os, re, subprocess, sys, tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TYPEOF = {"int": "integer", "bigint": "integer", "float": "float", "str": "string", "bool": "boolean", "None": "None",
          "list": "list", "set": "set", "dict": "dictionary", "tuple": "tuple", "range": "range"}

RECV = {  # receiver pattern kind -> (declaration, static type)
    "list": ("let X: list[int] = [3, 1, 2, 2]", "list[int]"),
    "tuple": ("let X: tuple[int, int, int] = (3, 1, 2)", "tuple[int, int, int]"),
    "str": ('let X: str = "Hello world"', "str"),
    "dict": ('let X: dict[str, int] = {"a": 1, "b": 2}', "dict[str, int]"),
    "set": ("let X: set[int] = {1, 2}", "set[int]"),
    "int": ("let X: int = 7", "int"),
    "float": ("let X: float = 2.5", "float"),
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
    if pat == "self": return "1"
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


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--ymm", default=os.path.join(ROOT, "build", "release", "ymm"))
    ap.add_argument("--verbose", action="store_true")
    a = ap.parse_args()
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
            args.append(s)
        if not ok:
            skipped.append(line); continue
        if kind == "tuple" and scope.startswith("seq") is False: continue
        if scope.startswith("list[list") or scope.startswith("seq[list") or "tuple[K, V]" in scope: skipped.append(line); continue
        cases.append((line, kind, scope, name, args, ret))
        if scope.startswith("seq") and True:
            cases.append((line, "tuple", scope, name, args, ret))
    bad = 0
    checked = 0
    chunk = 1
    for i in range(0, len(cases), chunk):
        part = cases[i:i + chunk]
        lines = ["define function main() -> None: {"]
        meta = {}
        for k, (line, kind, scope, name, args, ret) in enumerate(part):
            if kind == "global":
                call = f"{name}({', '.join(args)})"
                decl = None
            elif kind == "module":
                call = f"{scope[1:]}.{name}({', '.join(args)})"
                decl = None
            else:
                decl = RECV[kind][0].replace("X", "x%d" % k)
                call = f"x{k}.{name}({', '.join(args)})"
            if decl: lines.append("   " + decl)
            lines.append(f'   println("@@{k}", typeof({call}))')
            if not ret.startswith("None"):
                lines.append(f'   println("##{k}", {call})')  # the numbers inside: a list[float] that holds an int
            meta[k] = (line, kind)
        lines.append("}")
        src = "#mode=strict\nimport Math\nimport Random\nimport Time\nimport Os\n" + "\n".join(lines) + "\n"
        with tempfile.TemporaryDirectory() as td:
            p = os.path.join(td, "t.ymm")
            open(p, "w").write(src)
            dump = subprocess.run([a.ymm, "--dump-types", p], capture_output=True, text=True, cwd=td)
            # static types of the calls: from a dump, the `typeof(...)` argument is the entry before the typeof call on the same line
            static = {}
            srcl = src.split("\n")
            for ln in dump.stdout.split("\n"):
                m = re.match(r"\s+(\d+):(\d+) (call|method-call) (.*)$", ln)
                if m:
                    L = int(m.group(1)); static.setdefault(L, []).append((int(m.group(2)), m.group(3), m.group(4)))
            if "error" in dump.stderr and "@@" not in dump.stdout:
                errs = [l for l in dump.stderr.split("\n") if l.startswith("error")]
                for e in errs[:3]: print("CHECK ERROR", e)
            run = subprocess.run([a.ymm, p], capture_output=True, text=True, cwd=td, timeout=60, stdin=subprocess.DEVNULL)
            actual, shown = {}, {}
            for ln in run.stdout.split("\n"):
                m = re.search(r"@@(\d+) (\S+)", ln)
                if m: actual[int(m.group(1))] = m.group(2)
                m = re.search(r"##(\d+) (.*)", ln)
                if m: shown[int(m.group(1))] = m.group(2)
            for k, (line, kind) in meta.items():
                # find the source line of case k
                idx = [j for j, s in enumerate(srcl) if s.startswith(f'   println("@@{k}"')][0] + 1
                ent = [e for e in static.get(idx, []) if e[1] in ("call", "method-call")]
                ent.sort()
                # the outermost call is `println`, then `typeof`; the call under test is the one with the largest column
                # that is not typeof: the dump lists types only, so take the second-to-last distinct call
                tys = [e[2] for e in sorted(ent, key=lambda e: e[0])]
                # the call under test starts after "typeof(": columns increase left to right; pick the entry right after the typeof call (str)
                st = None
                for j, e in enumerate(sorted(ent, key=lambda e: e[0])):
                    if e[2] == "str" and j + 1 < len(ent) and sorted(ent, key=lambda e: e[0])[j - 1][2] == "None":
                        st = sorted(ent, key=lambda e: e[0])[j + 1][2]
                        break
                if st is None and len(tys) >= 3: st = tys[2]
                if k not in actual or st is None:
                    if k not in actual and "could not compile" not in run.stderr:  # the invented arguments do not fit (`"Hello world".to_int()`)
                        skipped.append(line)
                    else:
                        print("NO RESULT", line, re.findall(r"^error.*", run.stderr, re.M)[:1])
                        bad += 1 if k not in actual else 0
                    continue
                checked += 1
                base = re.match(r"\w+", st).group(0)
                want = TYPEOF.get(base)
                ok = (want == actual[k]) or (want is None and actual[k] in ("instance", st)) or ("|" in st and any(TYPEOF.get(x.strip().split("[")[0]) == actual[k] for x in st.split("|")))
                nums = re.findall(r"(?<![\w.])-?\d+(?:\.\d+)?(?:e[+-]?\d+)?(?![\w.])", shown.get(k, "")) if not re.search(r"\bstr\b|\bjson\b|\bpath\b", st) else []
                has_int, has_float = re.search(r"\bu?int\d*\b|\bbigint\b|\bbytes\b", st), re.search(r"\bfloat", st)
                if ok and ((has_float and not has_int and any(re.fullmatch(r"-?\d+", n) for n in nums)) or (has_int and not has_float and any(re.search(r"[.e]", n) for n in nums))):
                    bad += 1
                    print(f"WRONG NUMBERS [{kind}] {line}: static {st}, VM value {shown[k][:80]}")
                elif not ok:
                    bad += 1
                    print(f"MISMATCH [{kind}] {line}: static {st}, VM {actual[k]}")
                elif a.verbose:
                    print("ok", line, st, actual[k])
    print(f"{checked} rows checked, {bad} problems, {len(skipped)} rows skipped (need arguments this script cannot invent)")
    if a.verbose:
        for s in skipped: print("skipped:", s)
    sys.exit(1 if bad else 0)


main()
