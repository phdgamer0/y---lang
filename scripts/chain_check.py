#!/usr/bin/env python3
"""Chains of built-in methods: `m.upper(false).reverse().find("a")`. A method that changes its receiver hands that very value on, one that makes a copy hands on the copy, so a
chain may or may not change `m`. Random chains of two or three methods of str, list, dict and set (the rows of src/strict_sigs.cpp), on a variable, a field, an element and a const,
printed with the receiver after them: the VM against strict native code. Chains the checker or the strict backend refuses are left out and counted.

    scripts/chain_check.py --ymm build/inst/ymm [-j N] [--count 4000] [--seed 1] [--out DIR]"""
import argparse, collections, os, random, re, subprocess, sys, tempfile
from concurrent.futures import ThreadPoolExecutor
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import transpile_check as tc  # its -O0 build with a precompiled header, cached by the emitted C++
from strict_sigcheck import rows, sample, split

KINDS = {  # type -> (value, row prefixes, element, kind for strict_sigcheck.sample, a change made later to the receiver)
    "str": ('"aB cb"', ("str",), None, "str", 'append("#")'),
    "list[int]": ("[3, 1, 2, 1]", ("list[T]", "!list[T]", "seq[T]"), "int", "list", "append(7)"),
    "list[str]": ('["b", "a", "cb", "a"]', ("list[T]", "!list[T]", "seq[T]"), "str", "str", 'append("z")'),
    "list[list[int]]": ("[[2, 1], [3], [2, 1]]", ("list[T]", "!list[T]", "seq[T]", "list[list[U]]"), "list[int]", "list", "append([7])"),
    "dict[str, int]": ('{"b": 2, "a": 1}', ("dict[K, V]", "!dict[K, V]"), None, "dict", 'update({"z": 7})'),
    "set[int]": ("{3, 1, 2}", ("set[T]", "!set[T]"), "int", "set", "add(7)"),
}
SKIP = {"shuffle", "sample", "reserve", "pop", "before", "after", "between", "ascii"}  # random results; an order of its own; `str` in the table, but None when the text is not there


def arg(r, pat, kind, elem):
    if pat == "bool": return r.choice(["true", "false"])
    if pat == "int": return str(r.choice([0, 1, 2, 3, 6]))
    if pat == "str": return r.choice(['"a"', '"b"', '"B"', '"cb"', '" "', '"-"'])
    if pat == "T" and elem: return {"int": "1", "str": '"a"', "list[int]": "[3]"}[elem]
    if re.match(r"(iter|cont|list|seq)\[T\]$", pat): return {"int": "[1, 5]", "str": '["a", "q"]', "list[int]": "[[3], [4]]"}[elem]
    if elem == "list[int]" and "function" in pat: return None
    return sample(pat, kind)


def methods(t):
    """random calls of every row: a list of functions of a random generator"""
    _, pre, elem, kind, _ = KINDS[t]
    out = []
    for row in rows():
        m = re.match(r"(!?[a-z]+(?:\[.*?\]+)?)\.(\w+)\((.*)\) -> (.*)$", row)
        if not m or m.group(1) not in pre or m.group(2) in SKIP: continue
        ps, ret = split(m.group(3)), m.group(4).split(" | ")[0]
        gives = t if ret in ("self", "list[T]", "dict[K, V]", "set[T]") or ret == t.split("[")[0] else {"T": elem, "K": "str", "list[K]": "list[str]", "list[V]": "list[int]", "list[str]": "list[str]", "str": "str"}.get(ret)
        def make(r, name=m.group(2), ps=ps, gives=gives):
            a = []
            for p in ps:
                if p.startswith("*"): return None
                pat = p.split(":", 1)[1] if ":" in p else p
                if ("?" in pat or "=" in pat) and r.random() < 0.4: break
                v = arg(r, pat.split("=")[0].replace("?", "").strip(), kind, elem)
                if v is None: return None
                a.append(v)
            return f"{name}({', '.join(a)})", gives
        out.append(make)
    return out


def case(r, ms):
    t = r.choices(list(KINDS), [5, 3, 3, 2, 1, 1])[0]
    val, _, _, _, later = KINDS[t]
    calls, now = [], t
    for _ in range(r.choice([2, 2, 2, 3])):
        c = r.choice(ms[now])(r) if now in ms else None
        if c is None: break
        calls.append(c[0])
        now = c[1]
    if len(calls) < 2: return None
    ch = ".".join(calls)
    return r.choice([
        f"let m: {t} = {val} println(m.{ch}, m)", f"let m: {t} = {val} println(m.{ch}, m)", f"let m: {t} = {val} m.{ch} println(m)",
        f"let h := H() println(h.f{list(KINDS).index(t)}.{ch}, h.f{list(KINDS).index(t)})", f"let q: list[{t}] = [{val}, {val}] println(q[0].{ch}, q)",
        f"let m: {t} = {val} let w := m.{ch} println(w, m) m.{later} println(w, m)",
        f"let {'const ' * (r.random() < 0.3)}m: {t} = {val} println(m.{ch}, m)"])


HEAD = "#mode=strict\ndefine class H: {\n#protected:\n#private:\n#public:\n\tdefine function __construct__() -> object: {\n" + "".join(f"\t\tlet self.f{i}: {t} = {KINDS[t][0]}\n" for i, t in enumerate(KINDS)) + "\t}\n}\n"


def program(cs):
    out, fn = [HEAD.rstrip("\n")], []
    for k in range(0, len(cs), 40):
        fn.append(f"t{k}")
        out += [f"define function t{k}() -> None: {{"] + [f"\ttry: {{ println(\"@\") {c} }} catch Error as e do: {{ println(e.__class_name__, e.message) }}" for c in cs[k:k + 40]] + ["}"]
    return "\n".join(out + ["define function main() -> None: {"] + [f"\t{f}()" for f in fn] + ["}"]) + "\n"


def compare(o, y, cs, prog, what):
    d = o.out or tempfile.mkdtemp(prefix=what + "_")
    os.makedirs(d, exist_ok=True)
    files = max(o.j, len(cs) // 150)
    os.environ.setdefault("YLANG_HOME", os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
    env = tc.Env(y, tc.default_scratch(y))

    def run(i):
        part, left, p, cpp = cs[i::files], collections.Counter(), f"{d}/c{i}.ymm", f"{d}/c{i}.cpp"
        while part:
            src = prog(part)
            open(p, "w").write(src)
            g = subprocess.run([y, "--emit-cpp", "--strict-report", f"c{i}.ymm", "-o", cpp], cwd=d, capture_output=True, text=True, errors="backslashreplace")
            t = g.stdout + g.stderr
            if re.search(r"^strict-native: yes", t, re.M): break
            m = re.search(r"^strict-native: no: (.*?) at (\d+):", t, re.M)
            lines = {int(m.group(2))} if m else {int(x) for x in re.findall(r"^error.*\n\s*--> [^\n:]*:(\d+):", t, re.M)}
            text = src.split("\n")
            gone = {c for c in part if any(f' {c} }} catch' in text[n - 1] for n in lines)}
            if not gone: return 0, left, [f"c{i}.ymm: {t[:400]}"]
            left[m.group(1)[:100] if m else "checker"] += len(gone)
            part = [c for c in part if c not in gone]
        if not part: return 0, left, []
        vm = subprocess.run([y, "--quiet", p], capture_output=True, text=True, errors="backslashreplace").stdout.split("@\n")[1:]
        if not os.path.exists(cpp): return 0, left, [f"c{i}.ymm is not emitted"]
        exe, why = tc.compile_cpp(env, cpp, open(cpp).read())
        if not exe: return 0, left, [f"c{i}.ymm does not build: {why}"]
        nat = subprocess.run([exe], capture_output=True, text=True, errors="backslashreplace").stdout.split("@\n")[1:]
        vm, nat = ([re.sub(r" at 0x[0-9a-f]+>", ">", x) for x in v] for v in (vm, nat))  # an object's address
        bad = [f"{c}\n    VM:     {a!r}\n    native: {b!r}" for c, a, b in zip(part, vm, nat) if a != b]
        if not len(part) == len(vm) == len(nat): bad.append(f"c{i}.ymm: {len(part)} cases, {len(vm)} answers of the VM, {len(nat)} native")
        return len(part), left, bad

    with ThreadPoolExecutor(o.j) as ex: res = list(ex.map(run, range(files)))
    for _, _, bad in res: print("\n".join(bad)) if bad else None
    left = sum((l for _, l, _ in res), collections.Counter())
    for why, n in left.most_common(12): print(f"  left out {n:4}  {why}")
    bad = sum(len(b) for _, _, b in res)
    print(f"{sum(n for n, _, _ in res)} {what} compared, {sum(left.values())} left out, {bad} different")
    return bad > 0


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--ymm", required=True); ap.add_argument("-j", type=int, default=6); ap.add_argument("--count", type=int, default=4000); ap.add_argument("--seed", type=int, default=1); ap.add_argument("--out")
    o = ap.parse_args()
    r, ms = random.Random(o.seed), {t: methods(t) for t in KINDS}
    sys.exit(compare(o, os.path.abspath(o.ymm), list(dict.fromkeys(c for c in (case(r, ms) for _ in range(o.count)) if c)), program, "chains"))


if __name__ == "__main__":
    main()
