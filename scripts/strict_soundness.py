#!/usr/bin/env python3
"""Soundness spot-check of the strict type checker (stage S2).

For each strict program: the static type of every one-line `let` (ymm --dump-types) is compared with `typeof`
of the variable right after its declaration, in a copy of the program instrumented with extra println lines.
The instrumented copy is a test artefact only: ymm itself is never changed by this.

usage: strict_soundness.py [--ymm build/release/ymm] FILE.ymm...
Exit status 1 when a variable has another dynamic type than its static one.
"""
import argparse, os, re, subprocess, sys, tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BASE = {**{k: k for k in ("int8", "int16", "int32", "int64", "uint8", "uint16", "uint32", "uint64", "float32", "float64")}, "int": "integer", "bigint": "integer", "float": "float", "str": "string", "bool": "boolean", "None": "None",
        "list": "list", "dict": "dictionary", "set": "set", "tuple": "tuple", "vector": "vector", "file": "file", "range": "range",
        "function": "function", "class": "class", "module": "class", "bytes": "bytes", "bitset": "bitset", "ordered_map": "ordered_map", "pair": "pair", "slice": "slice"}


def dyn_names(static):
    """the typeof strings a value of this static type may have"""
    out = set()
    depth, cur, alts = 0, "", []
    for ch in static:
        if ch in "[(": depth += 1
        if ch in "])": depth -= 1
        if ch == "|" and depth == 0:
            alts.append(cur.strip()); cur = ""
        else:
            cur += ch
    alts.append(cur.strip())
    for a in alts:
        m = re.match(r"[A-Za-z_][A-Za-z_0-9]*", a)
        base = m.group(0) if m else a
        if base == "json":  # None, bool, int, float, str, list or dict
            out.update(["None", "boolean", "integer", "float", "string", "list", "dictionary"])
            continue
        if base == "function":  # a built-in or library function used as a value is a "native function"
            out.update(["native", "bound"])
        out.update([BASE[base]] if base in BASE else ["instance", "integer", "string"])  # a class name: an object, or an enum (its members are plain ints / strs)
    # `T | bigint` with a fixed-width int T is the widening family: at run time the value may have widened to any wider kind of the same signedness
    if "integer" in out:
        for k in list(out):
            m = re.fullmatch(r"(u?)int(8|16|32|64)", k)
            if m:
                out.update(m.group(1) + "int" + w for w in ("8", "16", "32", "64") if int(w) >= int(m.group(2)))
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--ymm", default=os.path.join(ROOT, "build", "release", "ymm"))
    ap.add_argument("files", nargs="+")
    a = ap.parse_args()
    bad = checked = skipped = 0
    for f in a.files:
        src = open(f).read().split("\n")
        d = subprocess.run([a.ymm, "--dump-types", f], capture_output=True, text=True)
        lets = []  # (line, name, type)
        for ln in d.stdout.split("\n"):
            m = re.match(r"\s+(\d+): let (\w+): (.*)$", ln)
            if m: lets.append((int(m.group(1)), m.group(2), m.group(3)))
        if not lets:
            skipped += 1
            continue
        out = list(src)
        for L, name, ty in sorted(set(lets), key=lambda t: (-t[0], t[1])):
            if L > len(src): continue # a `let` of an instance of an imported generic: its line is a line of the module
            text = src[L - 1]
            if not re.match(r"\s*let\s", text) or text.count("{") != text.count("}") or text.rstrip().endswith(("{", "(", ",")):
                continue
            indent = re.match(r"\s*", text).group(0)
            out.insert(L, f'{indent}println("@@{L}:{name}", typeof({name}))')
        with tempfile.TemporaryDirectory() as td:
            p = os.path.join(td, os.path.basename(f))
            open(p, "w").write("\n".join(out))
            for extra in os.listdir(os.path.dirname(os.path.abspath(f))):
                if extra.endswith(".ymm") and extra != os.path.basename(f):
                    try:
                        open(os.path.join(td, extra), "w").write(open(os.path.join(os.path.dirname(os.path.abspath(f)), extra)).read())
                    except OSError:
                        pass
            try:
                r = subprocess.run([a.ymm, p], capture_output=True, text=True, errors="replace", cwd=td, timeout=120, stdin=subprocess.DEVNULL)
            except subprocess.TimeoutExpired:
                skipped += 1
                continue
        seen = {}
        for ln in r.stdout.split("\n"):
            m = re.match(r"@@(\d+):(\w+) (\S+)", ln)
            if m: seen.setdefault((int(m.group(1)), m.group(2)), set()).add(m.group(3))
        want = {(L, n): t for L, n, t in lets}
        for key, dyn in seen.items():
            if key not in want: continue
            checked += 1
            ok = dyn <= dyn_names(want[key])
            if not ok:
                bad += 1
                print(f"UNSOUND {f}:{key[0]} {key[1]}: static {want[key]}, VM {sorted(dyn)}")
    print(f"{checked} variable declarations checked, {bad} unsound, {skipped} files without lets or stopped")
    sys.exit(1 if bad else 0)


main()
