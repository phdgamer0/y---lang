#!/usr/bin/env python3
"""One type in one place: thousands of small strict programs, each of which uses one type (`T`) in one place (`P`). A native program includes only the parts of the runtime
that its text names (src/transpiler/strict_emit_headers.cpp), so a part that a bigger program brings by accident is missing in a small one; and a combination that no test
uses can be accepted by the emitter although its C++ does not compile. Every C++ text is compiled once, without a link: GCC names an inline function that is used and never
defined. Run it after a change to include/ylang/strict_rt_*.hpp, scripts/gen_emit_layers.py or to what the emitter accepts.

usage: strict_alone_check.py [--ymm build/release/ymm] [--jobs 3] [--json FILE] [program.ymm ...]   (programs: these instead of the matrix)"""
import argparse, collections, hashlib, json, os, re, shutil, subprocess, sys, tempfile, threading
from concurrent.futures import ThreadPoolExecutor

R = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ap = argparse.ArgumentParser()
ap.add_argument("--ymm", default=R + "/build/release/ymm")
ap.add_argument("--jobs", type=int, default=3)
ap.add_argument("--json", help="write the failing programs with their messages here")
ap.add_argument("programs", nargs="*")
a = ap.parse_args()
ymm = os.path.abspath(a.ymm)
CLS = '''define class C: {
   #public:
      let self.n: int = 0
      define function __construct__(n: int) -> object: { self.n = n }
   #protected:
   #private:
}
'''
EQ = CLS.replace('class C', 'class E').replace('   #protected:', '''      define function __equal__(const o: E) -> bool: { return self.n === o.n }
      define function __less__(const o: E) -> bool: { return self.n < o.n }
      define function __hash__() -> int: { return self.n }
      define function __inspect__() -> str: { return f"E<{self.n}>" }
   #protected:''')
EN = 'define enum Color: { RED = 1, GREEN = 2 }\n'
# name -> (declarations, type, value a, value b)
T = {
 'int': ('', 'int', '3', '4'), 'float': ('', 'float', '1.5', '2.5'), 'bool': ('', 'bool', 'true', 'false'), 'str': ('', 'str', '"ab"', '"cd"'), 'bigint': ('', 'bigint', 'bigint(5)', 'bigint(6)'),
 'list int': ('', 'list[int]', '[1, 2]', '[1, 3]'), 'list float': ('', 'list[float]', '[1.5]', '[2.5]'), 'list bool': ('', 'list[bool]', '[true]', '[false]'), 'list str': ('', 'list[str]', '["a"]', '["b"]'),
 'rows': ('', 'list[list[int]]', '[[1], [2]]', '[[1], [3]]'), 'rows str': ('', 'list[list[str]]', '[["a"]]', '[["b"]]'), 'dict si': ('', 'dict[str, int]', '{"a": 1}', '{"b": 2}'), 'dict is': ('', 'dict[int, str]', '{1: "a"}', '{2: "b"}'),
 'dict rows': ('', 'dict[str, list[int]]', '{"a": [1]}', '{"b": [2]}'), 'dict tuple': ('', 'dict[tuple[int, int], int]', '{(1, 2): 3}', '{(1, 3): 3}'), 'set int': ('', 'set[int]', '{1, 2}', '{3}'), 'set str': ('', 'set[str]', '{"a"}', '{"b"}'),
 'tuple is': ('', 'tuple[int, str]', '(1, "a")', '(2, "b")'), 'tuple ii': ('', 'tuple[int, int]', '(1, 2)', '(1, 3)'), 'tuple nested': ('', 'tuple[int, tuple[float, bool]]', '(1, (1.5, true))', '(1, (2.5, true))'), 'tuple list': ('', 'tuple[int, list[int]]', '(1, [2])', '(1, [3])'),
 'list tuple': ('', 'list[tuple[int, str]]', '[(1, "a")]', '[(2, "b")]'), 'opt int': ('', 'int | None', '3', 'None'), 'opt str': ('', 'str | None', '"a"', 'None'), 'union': ('', 'int | str', '3', '"a"'), 'num': ('', 'int | float', '3', '1.5'),
 'list union': ('', 'list[int | str]', '[1, "a"]', '[2]'), 'list opt': ('', 'list[int | None]', '[1, None]', '[2]'), 'object': (CLS, 'C', 'C(1)', 'C(2)'), 'object eq': (EQ, 'E', 'E(1)', 'E(2)'), 'opt object': (CLS, 'C | None', 'C(1)', 'None'),
 'list object': (CLS, 'list[C]', '[C(1)]', '[C(2)]'), 'list object eq': (EQ, 'list[E]', '[E(1)]', '[E(2)]'), 'tuple object': (CLS, 'tuple[C, C]', '(C(1), C(2))', '(C(3), C(4))'), 'tuple object int': (CLS, 'tuple[C, int]', '(C(1), 2)', '(C(3), 4)'),
 'dict object': (CLS, 'dict[str, C]', '{"a": C(1)}', '{"b": C(2)}'), 'set object': (EQ, 'set[E]', '{E(1)}', '{E(2)}'), 'enum': (EN, 'Color', 'Color.RED', 'Color.GREEN'), 'list enum': (EN, 'list[Color]', '[Color.RED]', '[Color.GREEN]'),
 'int32': ('', 'int32', 'int32(3)', 'int32(4)'), 'uint8': ('', 'uint8', 'uint8(3)', 'uint8(4)'), 'float32': ('', 'float32', 'float32(1.5)', 'float32(2.5)'), 'uint64': ('', 'uint64', 'uint64(3)', 'uint64(4)'), 'list int32': ('', 'list[int32]', '[int32(1)]', '[int32(2)]'),
 'range': ('', 'range', '0..4', '0..5'), 'bytes': ('', 'bytes', 'bytes("ab")', 'bytes("cd")'), 'vector': ('', 'vector', '<1, 2, 3>', '<4, 5, 6>'), 'pair': ('', 'pair[str, int]', 'pair("a", 1)', 'pair("b", 2)'), 'fn': ('define function twice(const x: int) -> int: { return x * 2 }\ndefine function thrice(const x: int) -> int: { return x * 3 }\n', 'function[(int) -> int]', 'twice', 'thrice'),
 'bitset': ('', 'bitset[8]', 'bitset[8]()', 'bitset[8]()'), 'ordered map': ('', 'ordered_map[int, str]', 'ordered_map[int, str]()', 'ordered_map[int, str]()'), 'stack array': ('', 'stack_array[int, 3]', '[1, 2, 3]', '[1, 2, 4]'), 'matrix': ('', 'stack_array[stack_array[int, 2], 2]', '[[1, 2], [3, 4]]', '[[1, 2], [3, 5]]'),
}
# name -> (declarations with @T @A @B, statements of main)
P = {
 'print': ('', 'println(x)'), 'print literal': ('', 'println(@A)'), 'print two': ('', 'println(x, y)'), 'text': ('', 'println(f"<{x}>")'), 'string()': ('', 'println(string(x))'), 'repr': ('', 'println(repr(x))'), 'typeof': ('', 'println(typeof(x))'),
 '===': ('', 'println(x === y)'), '!==': ('', 'println(x !== y)'), '<': ('', 'println(x < y)'), '>=': ('', 'println(x >= y)'), '+': ('', 'println(x + y)'), '*': ('', 'println(x * 2)'), '-': ('', 'println(x - y)'), 'neg': ('', 'println(-x)'), '//': ('', 'println(x // y)'), '%': ('', 'println(x % y)'), '**': ('', 'println(x ** 2)'), '&&': ('', 'println(x && y)'), '||': ('', 'println(x || y)'), '<<': ('', 'println(x << 1)'),
 'not': ('', 'println(not x)'), 'if': ('', 'if x: { println("yes") }'), 'and': ('', 'println(x and y)'), 'ternary': ('', 'println(x if 1 < 2 else y)'), 'is None': ('', 'println(x is None)'), 'is same': ('', 'println(x is y)'),
 'copy': ('', 'let const c: @T = $x\nprintln(c)'), 'rebind': ('', 'x = y\nprintln(x)'), 'length': ('', 'println(length(x))'), 'index': ('', 'println(x[0])'), 'index store': ('', 'x[0] = y[0]\nprintln(x)'), 'slice': ('', 'println(x[0:1])'), 'for': ('', 'for const e in x do: { println(e) }'), 'for ref': ('', 'for @e in x do: { println(e) }'), 'enumerate': ('', 'for const i, e in enumerate(x) do: { println(i, e) }'), 'zip': ('', 'for const a, b in zip(x, y) do: { println(a, b) }'),
 'unpack': ('', 'let a, b = x\nprintln(a, b)'), 'sorted': ('', 'println(sorted(x))'), 'reversed': ('', 'println(reversed(x))'), 'sum': ('', 'println(sum(x))'), 'max': ('', 'println(max(x))'), 'max two': ('', 'println(max(x, y))'), 'abs': ('', 'println(abs(x))'), 'in list': ('', 'let const l: list[@T] = [x, y]\nprintln(l)'), 'is in list': ('', 'let const l: list[@T] = [x, y]\nprintln(x is in l)'), 'index of': ('', 'let const l: list[@T] = [x, y]\nprintln(l.index(y))'), 'list sort': ('', 'let l: list[@T] = [y, x]\nl.sort()\nprintln(l)'),
 'append': ('', 'let l: list[@T] = [x]\nl.append(y)\nprintln(length(l))'), 'pop': ('', 'let l: list[@T] = [x, y]\nprintln(l.pop())'), 'list + list': ('', 'let const l: list[@T] = [x]\nprintln(l + [y])'), 'list === list': ('', 'let const l: list[@T] = [x]\nprintln(l === [y])'), 'list < list': ('', 'let const l: list[@T] = [x]\nprintln(l < [y])'), 'list * n': ('', 'println([x] * 2)'), 'comprehension': ('', 'println([e for e in [x, y]])'), 'list copy': ('', 'let const l: list[@T] = [x]\nlet const m: list[@T] = $l\nprintln(m)'),
 'in dict': ('', 'let const d: dict[str, @T] = {"k": x}\nprintln(d)'), 'dict get': ('', 'let const d: dict[str, @T] = {"k": x}\nprintln(d["k"])'), 'dict set': ('', 'let d: dict[str, @T] = {:}\nd["k"] = x\nprintln(length(d))'), 'dict key': ('', 'let const d: dict[@T, int] = {x: 1}\nprintln(d[x])'), 'dict items': ('', 'let const d: dict[str, @T] = {"k": x}\nfor const k, v in d.items() do: { println(k, v) }'), 'set of': ('', 'let const s: set[@T] = {x, y}\nprintln(length(s), x is in s)'),
 'in tuple': ('', 'let const t: tuple[int, @T] = (1, x)\nprintln(t)'), 'tuple of two': ('', 'println((x, y))'), 'tuple at': ('', 'let const t: tuple[int, @T] = (1, x)\nprintln(t[1])'), 'optional': ('', 'let o: @T | None = None\nprintln(o)\no = x\nprintln(o)'), 'union with str': ('', 'let o: @T | str = "s"\nprintln(o)\no = x\nprintln(o)'), 'swap': ('', 'swap(@x, @y)\nprintln(x)'), 'multi assign': ('', 'x, y = y, x\nprintln(x)'),
 'argument': ('define function f(const p: @T) -> None: { println(p) }', 'f(x)'), 'argument by value': ('define function f(p: @T) -> None: { p = @B\nprintln(p) }', 'f(x)\nprintln(x)'), 'argument by reference': ('define function f(p: @@T) -> None: { p = @B }', 'f(@x)\nprintln(x)'), 'default argument': ('define function f(const p: @T = @A) -> None: { println(p) }', 'f()'), 'named argument': ('define function f(const p: @T) -> None: { println(p) }', 'f(%p=x)'), 'variadic': ('define function f(*ps: @T) -> None: { println(length(ps)) }', 'f(x, y)'),
 'result': ('define function f() -> @T: { return @A }', 'println(f())'), 'result or none': ('define function f(const n: int) -> @T | None: { if n > 1: { return @A }\nreturn None }', 'println(f(1))\nprintln(f(2))'), 'result tuple': ('define function f() -> tuple[int, @T]: { return (1, @A) }', 'let a, b = f()\nprintln(a, b)'), 'generic': ('define function g[U](const p: U) -> U: { return p }', 'println(g(x))'), 'cached': ('define cached function f(const p: @T) -> int: { return 1 }', 'println(f(x), f(x))'),
 'field': ('define class H: {\n#public:\ndefine function __construct__(p: @T) -> object: { let self.f: @T = p }\n#protected:\n#private:\n}', 'let const h: H = H(x)\nprintln(h.f)'), 'field store': ('define class H: {\n#public:\ndefine function __construct__(p: @T) -> object: { let self.f: @T = p }\n#protected:\n#private:\n}', 'let h: H = H(x)\nh.f = y\nprintln(h.f)'), 'object copy': ('define class H: {\n#public:\ndefine function __construct__(p: @T) -> object: { let self.f: @T = p }\n#protected:\n#private:\n}', 'let const h: H = H(x)\nlet const k: H = $h\nprintln(k.f)'), 'object ===': ('define class H: {\n#public:\ndefine function __construct__(p: @T) -> object: { let self.f: @T = p }\n#protected:\n#private:\n}', 'println(H(x) === H(y))'), 'static field': ('define class S: {\n#public:\nlet f: @T = @A\n#protected:\n#private:\n}', 'println(S.f)'),
 'lambda': ('', 'let const g: function[() -> @T] = define lambda function<<x>>() -> @T: { return x }\nprintln(g())'), 'lambda by reference': ('', 'let const g: function[() -> None] = define lambda function<<@x>>() -> None: { x = @B }\ng()\nprintln(x)'), 'nested function': ('', 'define function n() -> None: { println("in") }\nn()\nprintln(x)'),
 'global': ('let g: @T = @A', 'println(g)\ng = x\nprintln(g)'), 'const global': ('let const g: @T = @A', 'println(g)'), 'reference': ('', 'let r: @@T = @x\nprintln(r)'), 'raise text': ('', 'try: { throw ValueError(string(x)) } catch ValueError as e do: { println(e.message) }'), 'switch': ('', 'switch x: { case @A then do: { println("a")\nbreak } default do: { println("other")\nbreak } }'), 'while': ('', 'let n: int = 0\nwhile n < 2 do: { println(x)\nn++ }'), 'filter': ('', 'println(length([x, y].filter(define lambda function(const e: @T) -> bool: { return true })))'), 'map': ('', 'println([x, y].map(define lambda function(const e: @T) -> int: { return 1 }))'), 'sorted by': ('', 'println(length([x, y].sorted_by(define lambda function(const e: @T) -> int: { return 1 })))'),
 'print err': ('', 'eprintln(x)'), 'task': ('define function f(const p: @T) -> int: { return 1 }', 'let t: Task[int] = spawn f(x)\nprintln(t.join())'), 'deep list': ('', 'let const l: list[list[@T]] = [[x], [y]]\nprintln(l)'), 'dict of list': ('', 'let const d: dict[int, list[@T]] = {1: [x]}\nprintln(d)'), 'list of dict': ('', 'let const l: list[dict[str, @T]] = [{"k": x}]\nprintln(l)'), 'keys': ('', 'println(x.keys())'), 'values': ('', 'println(x.values())'), 'items': ('', 'println(x.items())'), 'union set': ('', 'println(x.union(y))'), 'count': ('', 'println([x, y].count(x))'), 'join': ('', 'println(",".join(x))'), 'upper': ('', 'println(x.uppered())'), 'split': ('', 'println(x.split("b"))'), 'int()': ('', 'println(int(x))'), 'float()': ('', 'println(float(x))'), 'list()': ('', 'println(list(x))'), 'hash': ('', 'println(hash(x) === hash(x))'), 'json': ('', 'println(typeof(x) === typeof(y))'), 'is type': ('', 'println(x is @T)'),
}
tmp = tempfile.mkdtemp(prefix="alone")
FLAGS = ["-std=c++17", "-O0", "-fsyntax-only", "-ffp-contract=off", "-DYLANG_NO_HEAVY_INCLUDES", "-I" + R + "/include/ylang", "-I" + R + "/include", "-I" + R + "/src"]
INCLUDES = re.compile(r"(?:#include [^\n]*\n)+")


def prog(tn, pn):
    d, t, va, vb = T[tn]
    pd, body = P[pn]
    f = lambda s: s.replace('@@T', '@' + t).replace('@T', t).replace('@A', va).replace('@B', vb)
    uses = lambda n: re.search(r'(?<![\w"])' + n + r'\b', body) is not None
    lines = ([f('let x: @T = @A')] if uses('x') else []) + ([f('let y: @T = @B')] if uses('y') else []) + f(body).split('\n')
    return '#mode=strict\n' + d + (f(pd) + '\n' if pd else '') + 'define function main() -> None: {\n' + '\n'.join('   ' + l for l in lines) + '\n}\n'


def emit(k):
    """the C++ of a program: (key, file or None, why not / what makes the text different from another)"""
    if k[1]:
        f = tmp + "/" + re.sub(r"\W", lambda m: "%02x" % ord(m.group(0)), k[0] + "__" + k[1])
        open(f + ".ymm", "w").write(prog(*k))
        src = f + ".ymm"
    else:
        src = os.path.abspath(k[0])
        f = tmp + "/" + os.path.basename(src)[:-4]
    r = subprocess.run([ymm, "--emit-cpp", "--strict-report", src, "-o", f + ".cpp"], capture_output=True, text=True)
    out = r.stdout + r.stderr
    if "strict-native: yes" not in out:
        return k, None, "refused" if "strict-native: no" in out else "checker"
    t = open(f + ".cpp").read()
    names = tuple(sorted(set(re.findall(r"\b(?:ys|std)::\w+", re.sub(r'"(\\.|[^"\\])*"', '""', t)))))
    return k, f + ".cpp", (INCLUDES.search(t).group(0), names) if k[1] else k


locks, mine = {}, threading.Lock()


def pch(head):
    """the includes of a program as one precompiled header: 70 MB, so it goes when the programs with the same includes are done"""
    h = tmp + "/inc_" + hashlib.sha1(head.encode()).hexdigest()[:12] + ".hpp"
    with mine:
        lock = locks.setdefault(h, threading.Lock())
    with lock:
        if not os.path.exists(h + ".gch"):
            open(h, "w").write("#pragma once\n" + head)
            subprocess.run(["c++"] + [f for f in FLAGS if f != "-fsyntax-only"] + ["-w", "-x", "c++-header", h, "-o", h + ".gch"], capture_output=True)
    return h


def compile_(job):
    k, cpp = job
    text = open(cpp).read()
    m = INCLUDES.search(text)
    fast = cpp[:-4] + ".pre.cpp"
    open(fast, "w").write(text[: m.start()] + '#include "' + pch(m.group(0)) + '"\n' + "\n" * (m.group(0).count("\n") - 1) + text[m.end() :])
    r = subprocess.run(["c++"] + FLAGS + [fast], capture_output=True, text=True)
    os.unlink(fast)
    bad = [l for l in r.stderr.splitlines() if "used but never defined" in l or " error: " in l]
    if bad and all("ys::op_inc(Obj*)" in l or "ys::op_dec(Obj*)" in l for l in bad):  # named by an inline function of the core that this program may never call: the object file knows
        r = subprocess.run(["c++"] + [f for f in FLAGS if f not in ("-fsyntax-only", "-O0")] + ["-w", "-O1", "-c", cpp, "-o", cpp + ".o"], capture_output=True, text=True)
        if not r.returncode:
            u = subprocess.run(["nm", "-uC", cpp + ".o"], capture_output=True, text=True).stdout
            os.unlink(cpp + ".o")
            bad = [l.strip() for l in u.splitlines() if "ys::op_inc" in l or "ys::op_dec" in l]
    return k, cpp, bad


keys = [(p, "") for p in a.programs] or [(t, p) for t in T for p in P]
stat, seen, groups, found = collections.Counter(), set(), collections.OrderedDict(), []
try:
    with ThreadPoolExecutor(a.jobs) as ex:
        for k, cpp, what in ex.map(emit, keys):
            stat["native" if cpp else what] += 1
            if cpp and what not in seen:
                seen.add(what)
                groups.setdefault(INCLUDES.search(open(cpp).read()).group(0), []).append((k, cpp))
        for head, jobs in sorted(groups.items(), key=lambda g: -len(g[1])):
            for k, cpp, bad in ex.map(compile_, jobs):
                if bad:
                    found.append((k, bad, open(cpp[:-4] + ".ymm").read() if k[1] else ""))
                    print("FAIL", " / ".join(x for x in k if x) + ":", bad[0][:300].replace(R + "/", "").replace(tmp + "/", ""), flush=True)
            if os.path.exists(pch(head) + ".gch"):
                os.unlink(pch(head) + ".gch")
finally:
    shutil.rmtree(tmp, ignore_errors=True)
if a.json:
    json.dump(found, open(a.json, "w"), indent=1)
print("one feature alone: %d programs (%d native, %d refused by the emitter, %d by the checker), %d different C++ texts, %d do not compile" % (len(keys), stat["native"], stat["refused"], stat["checker"], len(seen), len(found)))
sys.exit(bool(found))
