#!/usr/bin/env python3
"""Differential test of the Regex scanner (src/transpiler/strict_emit_rxscan.cpp) against PCRE2.

Makes random patterns (inside and at the edge of the class the scanner takes) with texts made to hit the edges (matches, matches with junk around them, one-byte
changes, truncations, NUL, "\\n" at the end, bytes over 0x7f, long runs), puts them in generated programs (one pattern per function, every call kind:
search, match, find_all, find_iter, replace, search read in place) and runs each program three ways: natively with the scanners, natively with
YMM_NO_RXSCAN=1 (PCRE2 only) and on the VM (PCRE2). The three outputs must be equal.

usage: rxscan_diff.py --ymm build/release/ymm [--patterns 600] [--seed 1] [--chunk 120] [--texts 30] [--keep DIR] [-j 4]
"""
import argparse, os, random, re, subprocess, sys, tempfile, concurrent.futures as cf

ap = argparse.ArgumentParser()
ap.add_argument("--ymm", default="build/release/ymm")
ap.add_argument("--patterns", type=int, default=600, help="candidate patterns (only the accepted ones, and a few refused, go into the programs)")
ap.add_argument("--accepted", type=int, default=400, help="at most this many accepted patterns")
ap.add_argument("--refused", type=int, default=40)
ap.add_argument("--seed", type=int, default=1)
ap.add_argument("--chunk", type=int, default=110)
ap.add_argument("--texts", type=int, default=30)
ap.add_argument("--keep", default=None)
ap.add_argument("-j", type=int, default=3)
ap.add_argument("--gen", default=os.environ.get("YMM_BENCH_GEN", ""), help="the generated-headers folder of the CMake build dir (or YMM_BENCH_GEN)")
a = ap.parse_args()
YMM = os.path.abspath(a.ymm)
rnd = random.Random(a.seed)
W = tempfile.mkdtemp(prefix="rxdiff_", dir=a.keep) if a.keep else tempfile.mkdtemp(prefix="rxdiff_")

# ---- patterns: a tree that renders to the pattern and can make a text that matches it
CHARS = "ab01 -:/._=,"
INTERESTING = ["\n", "\r", "\t", "\x0b", "\x0c", "\x00", "\x7f", "\x80", "\xff", " ", "0", "9", "a", "b", "Z", "_", "-", "+", ".", "/", ":", '"', "[", "]", "=", ",", "x"]
BYTE = lambda ok: [chr(c) for c in range(256) if ok(chr(c))]
D = lambda c: "0" <= c <= "9"
S = lambda c: c in " \t\n\x0b\x0c\r"
Wd = lambda c: c.isascii() and (c.isalnum() or c == "_")
ATOMS = [  # (rendering, predicate on a character)
    ("\\d", D), ("\\D", lambda c: not D(c)), ("\\s", S), ("\\S", lambda c: not S(c)), ("\\w", Wd), ("\\W", lambda c: not Wd(c)), (".", lambda c: c != "\n"),
    ("[a-c]", lambda c: "a" <= c <= "c"), ("[^a]", lambda c: c != "a"), ("[\\d.]", lambda c: D(c) or c == "."), ("[+-]", lambda c: c in "+-"), ("[A-Z]", lambda c: "A" <= c <= "Z"),
    ("[^\\s]", lambda c: not S(c)), ("[\\w-]", lambda c: Wd(c) or c == "-"), ("[0-9a-f]", lambda c: c in "0123456789abcdef"), ("[^\\n]", lambda c: c != "\n"), ("[ab ]", lambda c: c in "ab "),
    ("[^0-9]", lambda c: not D(c)), ("[\\x00-\\x7f]", lambda c: ord(c) < 128),
]
LITS = [(c if c not in ".-" else "\\" + c, (lambda x: lambda c: c == x)(c)) for c in CHARS] + [("\\/", lambda c: c == "/"), ("\\.", lambda c: c == "."), ("\\[", lambda c: c == "["), ("\\]", lambda c: c == "]"), ("\\n", lambda c: c == "\n"), ("\\t", lambda c: c == "\t"), ('"', lambda c: c == '"'), ("\\(", lambda c: c == "("), ("\\{", lambda c: c == "{")]
QUANTS = ["", "", "", "", "", "*", "+", "?", "{2}", "{1,3}", "{2,}", "{0,2}", "{3}", "{4}", "{5}"]
ODD = ["*?", "+?", "??", "*+", "++", "{2}?", "{1,3}+"]  # lazy and possessive: the scanner refuses them


class N:
    def __init__(s, kind, text="", pred=None, q="", alts=None, cap=False, opt=False):
        s.kind, s.text, s.pred, s.q, s.alts, s.cap, s.opt = kind, text, pred, q, alts, cap, opt


def qrange(q):
    if q == "": return 1, 1
    if q == "*": return 0, 3
    if q == "+": return 1, 3
    if q == "?": return 0, 1
    m = re.match(r"\{(\d+)(?:(,)(\d*))?\}", q)
    lo = int(m.group(1))
    hi = lo if not m.group(2) else (int(m.group(3)) if m.group(3) else lo + 2)
    return lo, hi


def gen_node(depth):
    r = rnd.random()
    if r < 0.18 and depth < 3:
        alts = [gen_seq(depth + 1, rnd.randint(1, 3)) for _ in range(rnd.choice([1, 1, 2, 2, 3]))]
        cap = rnd.random() < 0.6
        opt = rnd.random() < 0.3
        return N("grp", alts=alts, cap=cap, opt=opt, q="?" if opt else "")
    if r < 0.6:
        t, p = rnd.choice(ATOMS)
    else:
        t, p = rnd.choice(LITS)
    q = rnd.choice(QUANTS)
    if rnd.random() < 0.04: q = (q or "+") + rnd.choice(["?", "+"])  # lazy / possessive
    return N("set", t, p, q)


def gen_seq(depth, n):
    return [gen_node(depth) for _ in range(n)]


def render(nodes):
    out = ""
    for n in nodes:
        if n.kind == "set": out += n.text + n.q
        else: out += ("(" if n.cap else "(?:") + "|".join(render(x) for x in n.alts) + ")" + n.q
    return out


def ngroups(nodes):
    return sum((1 if n.cap else 0) + sum(ngroups(x) for x in n.alts) for n in nodes if n.kind == "grp")


def sample(nodes):
    out = ""
    for n in nodes:
        lo, hi = qrange(n.q.rstrip("?+") if n.kind == "set" and len(n.q) > 1 and n.q[-1] in "?+" and n.q[:-1] else n.q)
        k = rnd.choice([lo, hi, rnd.randint(lo, hi + 1)])
        for _ in range(k):
            if n.kind == "set":
                ok = [c for c in BYTE(n.pred) if c.isprintable() or rnd.random() < 0.3] or BYTE(n.pred)
                out += rnd.choice(ok) if rnd.random() < 0.7 else rnd.choice([c for c in INTERESTING if n.pred(c)] or ok)
            else:
                out += sample(rnd.choice(n.alts))
    return out


def make_pattern():
    for _ in range(100):
        nodes = gen_seq(0, rnd.randint(1, 7))
        pat = ("^" if rnd.random() < 0.45 else "") + render(nodes) + ("$" if rnd.random() < 0.45 else "")
        if rnd.random() < 0.03: pat = rnd.choice(["(?i)", "\\b", "(?=", "(?<n>"]) + pat if pat[0] != "(" else pat  # odd things the scanner refuses (an invalid one is dropped below)
        if len(pat) <= 90 and "(?=" not in pat: return pat, nodes
    return "a", gen_seq(0, 1)


def mutate(t):
    r = rnd.random()
    if not t: return rnd.choice(INTERESTING)
    i = rnd.randrange(len(t) + 1)
    if r < 0.25: return t[:i] + t[i + 1:]
    if r < 0.5: return t[:i] + rnd.choice(INTERESTING) + t[i + 1:]
    if r < 0.65: return t[:i] + rnd.choice(INTERESTING) + t[i:]
    if r < 0.8: return t[:i]
    return t[:i] + t[max(0, i - 3):i] + t[i:]


def texts_for(nodes, n):
    ts = ["", "\n", "\x00", "\xff\xfe", "a", "0", " ", "\n\n"]
    ms = [sample(nodes) for _ in range(6)]
    for m in ms:
        ts.append(m)
        ts.append(m + "\n")
        ts.append(m + "\nz")
        ts.append("xx " + m + " yy")
        ts.append(m + "\x00")
        ts.append(m + m)
        ts.append(m + " " + sample(nodes) + "\n")
    while len(ts) < n:
        ts.append(mutate(rnd.choice(ms + ts[8:])))
    ts.append(ms[0] * 40 + "\n")
    ts.append((ms[0] + " ") * 30)
    ts.append("0" * 400 + ms[1])
    ts.append("a" * 300 + "\n" + ms[2])
    return ts[:n + 4]


def ylit(t):  # a y-- string literal for bytes held in latin-1 chars
    return '"' + "".join(c if 0x20 <= ord(c) < 0x7f and c not in '"\\' else "\\x%02x" % ord(c) for c in t) + '"'


def program(chunk):
    o = ["#mode=strict", "import Regex", ""]
    for i, (pat, nodes, ts) in enumerate(chunk):
        o.append("let const T%d: list[str] = [%s]" % (i, ", ".join(ylit(t) for t in ts)))
    for i, (pat, nodes, ts) in enumerate(chunk):
        P = ylit(pat)
        g = ngroups(nodes)
        reads = " + \"|\" + ".join("m[%d]" % k for k in range(g + 1))
        o += ["define function p%d(const texts: list[str]) -> int: {" % i,
              "   let n: int = 0",
              "   println(%s)" % ylit("P%d " % i + pat),
              "   for const t in texts do: {",
              "      let const a: list[str] = Regex.search(%s, t)" % P,
              "      let const m := Regex.search(%s, t)" % P,
              "      let const b: list[str] = Regex.find_all(%s, t)" % P,
              "      let const c: list[list[str]] = Regex.find_iter(%s, t)" % P,
              "      println(f\"{a}|{Regex.match(%s, t)}|{b}|{c}\")" % P,
              "      println(f\"{Regex.replace(%s, t, \"<>\")}|{Regex.replace(%s, t, \"[$&]\")}\")" % (P, P),
              "      if length(m) !== 0: { println(%s) } else: { println(\"none\") }" % ("f\"{length(m)}|" + "|".join("{m[%d]}" % k for k in range(g + 1)) + "\""),
              "      n++",
              "   }",
              "   return n", "}"]
    o += ["define function main() -> int: {", "   let total: int = 0"]
    for i in range(len(chunk)): o.append("   total += p%d(T%d)" % (i, i))
    o += ["   println(total)", "   return 0", "}"]
    return "\n".join(o) + "\n"


def run(cmd, env=None, cwd=None, timeout=1800):
    return subprocess.run(cmd, capture_output=True, env=dict(os.environ, **(env or {})), cwd=cwd, timeout=timeout)


# ---- 1. which candidates does the scanner take
cands = []
seen = set()
while len(cands) < a.patterns:
    pat, nodes = make_pattern()
    if pat in seen: continue
    seen.add(pat)
    cands.append((pat, nodes))
src = ["#mode=strict", "import Regex", "define function main() -> int: {", "   let n: int = 0"]
for pat, _ in cands: src.append("   if Regex.match(%s, \"\"): { n++ }" % ylit(pat))
src += ["   println(n)", "   return 0", "}"]
open(W + "/cand.ymm", "w").write("\n".join(src) + "\n")
r = run([YMM, "--emit-cpp", W + "/cand.ymm", "-o", W + "/cand.cpp"], env={"YMM_NO_FALLBACK": "1"})
accepted = set()
if os.path.exists(W + "/cand.cpp"):
    for m in re.finditer(r'static constexpr const char \*pattern = "(.*)";', open(W + "/cand.cpp", encoding="latin-1").read()):
        accepted.add(re.sub(r"\\([0-7]{3})", lambda x: chr(int(x.group(1), 8)), m.group(1)))
# candidates PCRE2 does not take are dropped (the program would stop with its error), found by running the VM on each batch
ok_pat = []
bad = []
for pat, nodes in cands:
    ok_pat.append((pat, nodes))
acc = [c for c in ok_pat if c[0] in accepted]
ref = [c for c in ok_pat if c[0] not in accepted]
print("candidates %d, accepted by the scanner %d, refused %d" % (len(cands), len(acc), len(ref)), flush=True)
rnd.shuffle(acc); rnd.shuffle(ref)
chosen = acc[:a.accepted] + ref[:a.refused]
# drop the patterns PCRE2 itself refuses: one program with each pattern in a try block on the VM
src = ["import Regex", "define function main() -> int: {"]
for pat, _ in chosen: src.append("   try: { Regex.match(%s, \"\") } catch RuntimeError as e do: { println(%s) }" % (ylit(pat), ylit("BAD " + pat)))
src += ["   return 0", "}"]
open(W + "/valid.ymm", "w").write("\n".join(src) + "\n")
vr = run([YMM, "--quiet", W + "/valid.ymm"]).stdout.decode("latin-1")
badp = {l[4:] for l in vr.split("\n") if l.startswith("BAD ")}
chosen = [c for c in chosen if c[0] not in badp]
print("invalid for PCRE2 (dropped): %d" % len(badp), flush=True)
progs = []
for k in range(0, len(chosen), a.chunk):
    chunk = [(p, n, texts_for(n, a.texts)) for p, n in chosen[k:k + a.chunk]]
    f = "%s/prog%d.ymm" % (W, len(progs))
    open(f, "w").write(program(chunk))
    progs.append((f, chunk))
pairs = sum(len(c[2]) for _, ch in progs for c in ch)
print("programs %d, patterns %d (accepted %d), (pattern, text) pairs %d, calls per pair 7" % (len(progs), len(chosen), sum(1 for c in chosen if c[0] in accepted), pairs), flush=True)


def build(f, exe, env):
    """ymm --emit-cpp, then the C++ compiler as scripts/app_bench.py does (`ymm -t` shares one CMake build dir, so two builds at once would clash)"""
    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    lib = os.path.dirname(YMM)
    r = run([YMM, "--emit-cpp", f, "-o", exe + ".cpp"], env=dict(env, YMM_NO_FALLBACK="1"))
    if not os.path.exists(exe + ".cpp"): return (r.stdout + r.stderr).decode("latin-1")[-1500:]
    r = run(["c++", "-std=c++17", "-O1", "-w", "-fPIE", "-ffp-contract=off", "-DYLANG_NO_HEAVY_INCLUDES", "-I" + a.gen, "-I" + root + "/include/ylang", "-I" + root + "/include", "-I" + root + "/src", exe + ".cpp", "-o", exe,
             "-no-pie", "-rdynamic", "-Wl,-rpath," + lib, lib + "/libylang_core.so", "-lm", "-ldl", "-lrt", "-pthread"])
    return None if r.returncode == 0 else r.stderr.decode("latin-1")[:1500]


def one(f):
    d = os.path.dirname(f)
    base = os.path.basename(f)[:-4]
    res = {}
    for mode, env in (("scan", {}), ("pcre", {"YMM_NO_RXSCAN": "1"})):
        exe = "%s/%s.%s.bin" % (d, base, mode)
        err = build(f, exe, env)
        if err: return f, "build failed (%s): %s" % (mode, err)
        res[mode] = run([exe], timeout=900).stdout
    res["vm"] = run([YMM, "--quiet", f], timeout=1800).stdout
    return f, res


diffs = 0
with cf.ThreadPoolExecutor(a.j) as ex:
    for f, res in ex.map(one, [p[0] for p in progs]):
        if isinstance(res, str):
            print(f, res); diffs += 1; continue
        # the VM prints a trailer line ("Program finished ...") only without --quiet
        same = res["scan"] == res["pcre"] == res["vm"]
        print("%s: scan %d bytes, pcre %d bytes, vm %d bytes: %s" % (os.path.basename(f), len(res["scan"]), len(res["pcre"]), len(res["vm"]), "equal" if same else "DIFFERENT"), flush=True)
        if not same:
            diffs += 1
            L = [res[k].split(b"\n") for k in ("scan", "pcre", "vm")]
            cur = b""
            shown = 0
            for i in range(max(map(len, L))):
                row = [l[i] if i < len(l) else b"<end>" for l in L]
                if row[0].startswith(b"P"): cur = row[0]
                if not (row[0] == row[1] == row[2]) and shown < 5:
                    shown += 1
                    print("  pattern line:", cur.decode("latin-1"), "\n    scan:", row[0], "\n    pcre:", row[1], "\n    vm:  ", row[2])
print("DIFFERENCES: %d" % diffs)
print("work dir:", W)
sys.exit(1 if diffs else 0)
