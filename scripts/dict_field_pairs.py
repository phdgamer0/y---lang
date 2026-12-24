#!/usr/bin/env python3
"""dict_field_pairs.py <ymm> <out folder> [-j N]: crosses the types of a dict field of a class with operations on it, writes one program for each pair, says for each
whether the native backend took it (strict-native: yes) or refused it, and compares the native output with the VM's (scripts/transpile_check.py --strict --native).
Prints the table (match / refused / differ) and the programs that differ. The number that differs must be 0."""
import json, os, re, subprocess, sys
Y = sys.argv[1]; OUT = sys.argv[2]; J = sys.argv[sys.argv.index('-j') + 1] if '-j' in sys.argv else '3'
PRE = '''#mode=strict
define class P: {
   #public:
      define function __construct__(n: int) -> object: { let self.n: int = n }
      define function bump() -> None: { self.n += 1 }
      define function __display__() -> str: { return f"P{self.n}" }
      define function __destruct__() -> None: { println(f"~P{self.n}") }
   #protected:
   #private:
}
'''
PRE_ND = PRE.replace('      define function __destruct__() -> None: { println(f"~P{self.n}") }\n', '')
# name: (type, literal, literal 2, element type, new element, in-place change of an element, key type, first key, new key)
T = {
 'DLI': ('dict[str, list[int]]', '{"a": [1, 2], "b": [3]}', '{"c": [4]}', 'list[int]', '[7]', '.append(9)', 'str', '"a"', '"z"'),
 'DLS': ('dict[str, list[str]]', '{"a": ["x", "y"], "b": ["w"]}', '{"c": ["v"]}', 'list[str]', '["q"]', '.append("t")', 'str', '"a"', '"z"'),
 'DP': ('dict[str, P]', '{"a": P(1), "b": P(2)}', '{"c": P(4)}', 'P', 'P(7)', '.bump()', 'str', '"a"', '"z"'),
 'DD': ('dict[str, dict[str, int]]', '{"a": {"x": 1}, "b": {"y": 2}}', '{"c": {"w": 4}}', 'dict[str, int]', '{"q": 7}', '["m"] = 5', 'str', '"a"', '"z"'),
 'IP': ('dict[int, P]', '{1: P(1), 2: P(2)}', '{3: P(4)}', 'P', 'P(7)', '.bump()', 'int', '1', '9'),
 'DS': ('dict[str, str]', '{"a": "x", "b": "y"}', '{"c": "v"}', 'str', '"q"', None, 'str', '"a"', '"z"'),
 'DI': ('dict[str, int]', '{"a": 1, "b": 2}', '{"c": 4}', 'int', '7', None, 'str', '"a"', '"z"'),
 'DPN': ('dict[str, P | None]', '{"a": P(1), "b": None}', '{"c": P(4)}', 'P | None', 'P(7)', None, 'str', '"a"', '"z"'),
 'DLP': ('dict[str, list[P]]', '{"a": [P(1)], "b": [P(2), P(3)]}', '{"c": [P(4)]}', 'list[P]', '[P(7)]', '.append(P(8))', 'str', '"a"', '"z"'),
}
def prog(tn, const_obj=False):
    t, lit, lit2, e, newe, mut, kt, k0, k1 = T[tn]
    B = {
     'init_lit': ['println(h.v)'],
     'init_empty': ['let e: E = E()', 'println(e.size(), e.v)', f'e.v[{k1}] = {newe}', 'println(e.size(), e.v)'],
     'assign_whole': [f'h.v = {lit2}', 'println(h.v)'],
     'assign_var': [f'let w: {t} = {lit2}', 'h.v = w', f'w[{k1}] = {newe}', 'println(h.v, w)'],
     'insert': [f'h.v[{k1}] = {newe}', 'println(h.v, length(h.v))'],
     'replace': [f'h.v[{k0}] = {newe}', 'println(h.v)'],
     'remove': [f'delete h.v[{k0}]', 'println(h.v, length(h.v))'],
     'in': [f'println({k0} is in h.v, {k1} is in h.v)'],
     'keys': ['for k in h.v do: { println(k) }', 'println(h.v.keys())'],
     'loop_insert': ['for k, x in h.v do: {', f'   h.v[{k1}] = {newe}', '   println(k)', '}', 'println(length(h.v))'],
     'loop_delete': ['for k in h.v.keys() do: {', '   delete h.v[k]', '}', 'println(h.v)'],
     'values': ['for x in h.v.values() do: { println(x) }'],
     'items': ['for k, x in h.v do: { println(k, x) }'],
     'read': [f'println(h.v[{k0}])', f'let x: {e} = h.v[{k0}]', 'println(x)'],
     'read_missing': [f'println(h.v[{k1}])'],
     'change_elem': [f'h.v[{k0}]{mut}' if mut else f'h.v[{k0}] = {newe}', 'println(h.v)'],
     'change_via_alias': [f'let x: {e} = h.v[{k0}]'] + ([f'x{mut}'] if mut else [f'x = {newe}']) + ['println(h.v, x)'],
     'pass_plain': ['pl(h.v)', f'pm(h.v)', 'println(h.v)'],
     'pass_const': ['pc(h.v)'],
     'pass_ref': ['pr(h.v)', 'println(h.v)'],
     'return_get': ['let g: ' + t + ' = h.get()', f'g[{k1}] = {newe}', 'println(g, h.v)'],
     'return_func': ['let g: ' + t + ' = ret(h)', f'g[{k0}]{mut}' if mut else f'g[{k0}] = {newe}', 'println(g, h.v)'],
     'return_mutate': ['h.get().clear()', 'println(h.v)'],
     'return_elem': [f'let x: {e} = h.first()', 'println(x)'],
     'method_put': [f'let q: Q = Q({lit})', f'q.put({k1}, {newe})', 'println(q.v)'],
     'alias_object': ['let h2: H = h', f'h2.v[{k1}] = {newe}', 'println(h.v, h2.v)'],
     'deep_copy': ['let h2: H = $h', f'h2.v[{k1}] = {newe}', f'h2.v[{k0}]{mut}' if mut else 'println(0)', 'println(h.v, h2.v)'],
     'copy_field': [f'let w: {t} = h.v', f'w[{k1}] = {newe}', f'w[{k0}]{mut}' if mut else 'println(0)', 'println(h.v, w)'],
     'deep_field': [f'let w: {t} = $h.v', f'w[{k1}] = {newe}', f'w[{k0}]{mut}' if mut else 'println(0)', 'println(h.v, w)'],
     'ctor_shares': [f'let w: {t} = {lit}', 'let h2: H = H(w)', f'w[{k1}] = {newe}', f'w[{k0}]{mut}' if mut else 'println(0)', 'println(h2.v, w)'],
     'print_len': ['println(length(h.v), typeof(h.v))'],
     'equal': [f'let h2: H = H({lit})', 'println(h.v === h2.v, h.v !== h2.v)'],
     'clear': ['h.v.clear()', 'println(h.v, length(h.v))'],
     'dtor_scope': ['println("end")'],
     'dtor_replace': [f'h.v = {{}}', 'println("end")'],
     'dtor_remove': [f'delete h.v[{k0}]', 'println("end")'],
     'in_list': ['let hs: list[H] = [h, H(' + lit2 + ')]', 'for q in hs do: { println(q.v) }'],
    }
    if const_obj:
        B = {k: v for k, v in B.items() if k in ('method_put_const',) or k in ('init_lit', 'insert', 'replace', 'remove', 'change_elem', 'change_via_alias', 'pass_plain', 'pass_ref', 'return_get', 'alias_object', 'copy_field', 'method_put', 'read', 'clear', 'deep_copy')}
    return B
progs = {}
for tn in T:
    for const_obj in (False, True):
        for op, body in prog(tn, const_obj).items(): progs[(tn, op, 'const' if const_obj else 'plain')] = body
def build(tn, op, c):
    t, lit, lit2, e, newe, mut, kt, k0, k1 = T[tn]
    pre = PRE if 'P' in t else PRE_ND
    body = progs[(tn, op, c)]
    qcls = f'''define class Q: {{
   #public:
      define function __construct__(v: {t}) -> object: {{ let self.v : {t} = v }}
      define function put(k: {kt}, x: {e}) -> None: {{ self.v[k] = x }}
   #protected:
   #private:
}}
''' if op == 'method_put' else ''
    hdr = f'''define class H: {{
   #public:
      define function __construct__(v: {t}) -> object: {{ let self.v : {t} = v }}
      define function get() -> {t}: {{ return self.v }}
      define function first() -> {e}: {{ return self.v[{k0}] }}
   #protected:
   #private:
}}
{qcls}define class E: {{
   #public:
      define function __construct__() -> object: {{ let self.v : {t} = {{}} }}
      define function size() -> int: {{ return length(self.v) }}
   #protected:
   #private:
}}
define function pl(x: {t}) -> None: {{ println(x) }}
define function pc(const x: {t}) -> None: {{ println(x, length(x)) }}
define function pr(@x: {t}) -> None: {{ x[{k1}] = {newe} }}
define function pm(x: {t}) -> None: {{ x[{k1}] = {newe} }}
define function ret(h: H) -> {t}: {{ return h.v }}
'''
    mk = f'let {"const " if c == "const" else ""}h: H = H({lit})'
    inner = '\n'.join('      ' + l for l in body)
    return pre + hdr + f'define function main() -> None: {{\n   {mk}\n   try: {{\n{inner}\n   }} catch Error as ex do: {{ println(ex.message) }}\n}}\n'
os.makedirs(OUT, exist_ok=True)
for f in os.listdir(OUT):
    if f.endswith('.ymm') or f.endswith('.expected'): os.remove(os.path.join(OUT, f))
names = {}
for key in progs:
    n = '_'.join(key); names[n] = key
    open(os.path.join(OUT, n + '.ymm'), 'w').write(build(*key))
refused = {}; static = set()
for n in names:
    r = subprocess.run([Y, '--emit-cpp', '--strict-report', os.path.join(OUT, n + '.ymm'), '-o', '/dev/null'], capture_output=True, text=True, stdin=subprocess.DEVNULL)
    m = re.search(r'^strict-native: (.*)$', r.stdout + r.stderr, re.M)
    if 'could not compile' in r.stdout + r.stderr: static.add(n) # the checker rejects the program (the VM does too): nothing to compare
    elif not m: refused[n] = 'no report'
    elif m.group(1) != 'yes': refused[n] = m.group(1)
native = [n for n in names if n not in refused and n not in static]
nd = OUT + '/native_only'; os.makedirs(nd, exist_ok=True)
for f in os.listdir(nd): os.remove(os.path.join(nd, f))
for n in native: os.symlink(os.path.join(OUT, n + '.ymm'), os.path.join(nd, n + '.ymm'))
js = OUT + '/result.json'
subprocess.run([sys.executable, os.path.join(os.path.dirname(os.path.abspath(__file__)), 'transpile_check.py'), '--ymm', Y, '--strict', '--native', '-j', J, '--json', js, nd], capture_output=True, text=True)
rows = json.load(open(js))['programs']
bad = {}
for r in rows:
    if r.get('class') != 'pass': bad[os.path.basename(r['path'])[:-4]] = (r.get('class'), r.get('reason', ''), r.get('detail', ''))
tab = {}
for n, (tn, op, c) in names.items():
    st = 'static' if n in static else 'refused' if n in refused else 'differ' if n in bad else 'match'
    tab.setdefault(tn, {}).setdefault(st, []).append(n)
print('%-5s %7s %8s %7s %7s' % ('type', 'match', 'refused', 'differ', 'static'))
tot = [0, 0, 0, 0]
for tn in T:
    m, rf, df, sc = (len(tab[tn].get(s, [])) for s in ('match', 'refused', 'differ', 'static'))
    tot[0] += m; tot[1] += rf; tot[2] += df; tot[3] += sc
    print('%-5s %7d %8d %7d %7d' % (tn, m, rf, df, sc))
print('total %7d %8d %7d %7d' % tuple(tot))
reasons = {}
for n, r in refused.items(): reasons.setdefault(r, []).append(n)
for r, ns in sorted(reasons.items(), key=lambda x: -len(x[1])): print('REFUSED x%d: %s  e.g. %s' % (len(ns), r, ns[0]))
for n, v in bad.items(): print('DIFFER', n, v)
