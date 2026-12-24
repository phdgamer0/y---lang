#!/usr/bin/env python3
"""name_scope_pairs.py <ymm> <out folder> [-j N]: the native analyses of `const` names and of boxed (shared-cell) variables used to work by NAME over the whole file. This writes programs in which
one function declares a name const / puts it in a list and another function has a plain variable of the same name, crossed with the type and the operation on that variable, plus the
conditional-of-strings shapes of D221, and compares native with VM (transpile_check.py --strict --native). Prints match / refused / differ; the number that differs must be 0."""
import json, os, re, subprocess, sys
Y = sys.argv[1]; OUT = sys.argv[2]; J = sys.argv[sys.argv.index('-j') + 1] if '-j' in sys.argv else '3'
# type: (declaration type, literal, element literal, in-place change, read)
T = {'LS': ('list[str]', '["a", "b"]', '"c"', '{v}.append("z")', '{v}'), 'LI': ('list[int]', '[1, 2]', '3', '{v}.append(9)', '{v}'),
     'S': ('str', '"ab"', '"c"', '{v} += "z"', '{v}'), 'LLI': ('list[list[int]]', '[[1], [2]]', '[3]', '{v}[0].append(9)', '{v}')}
def mk(tn, scope, op):
    t, lit, el, chg, rd = T[tn]
    v = 'm'
    other = {  # the other function: a name that is const / boxed there
      'const_other': f'define function other() -> None: {{\n   let const {v} : {t} = {lit}\n   println({rd.format(v=v)})\n}}\n',
      'boxed_other': f'define function other() -> None: {{\n   let {v} : {t} = {lit}\n   let holder : list[{t}] = [{v}]\n   println(holder)\n}}\n' if tn != 'S' else f'define function other() -> None: {{\n   let {v} : {t} = {lit}\n   let holder : list[{t}] = [{v}]\n   println(holder)\n}}\n',
      'const_global': f'let const {v} : {t} = {lit}\ndefine function other() -> None: {{\n   println({rd.format(v=v)})\n}}\n',
      'none': 'define function other() -> None: {\n   println(1)\n}\n',
    }[scope]
    body = {
      'change': [chg.format(v=v), f'println({rd.format(v=v)})'],
      'return': [f'return {rd.format(v=v)}'],
      'store': [f'let h : list[{t}] = [{v}]', chg.format(v=v), 'println(h)'],
      'param': [f'take({v})', f'println({rd.format(v=v)})'],
      'twice': [chg.format(v=v), chg.format(v=v), f'println({rd.format(v=v)})'],
    }[op]
    ret = f' -> {t}' if op == 'return' else ' -> None'
    if op == 'return': body = [f'let {v} : {t} = {lit}'] + body
    else: body = [f'let {v} : {t} = {lit}'] + body
    inner = '\n'.join('   ' + l for l in body)
    take = f'define function take(x: {t}) -> None: {{\n   println(x)\n}}\n' if op == 'param' else ''
    call = 'println(mine())' if op == 'return' else 'mine()'
    return f'#mode=strict\n{other}{take}define function mine(){ret}: {{\n{inner}\n}}\ndefine function main() -> None: {{\n   other()\n   {call}\n}}\n'
# D221 conditionals of strings
def cond_progs():
    P = {}
    P['cond_list_let'] = '''#mode=strict
define class Src: {
   #public:
      define function __construct__() -> object: { let self.obs : dict[str, list[str]] = {"a": ["x", "y"]} }
      define function get(k: str) -> list[str]: {
         if k is in self.obs: { return self.obs[k] }
         return []
      }
   #protected:
   #private:
}
define function main() -> None: {
   let s : Src = Src()
   let flag : bool = length(s.obs) > 0
   let const o : list[str] = s.get("a") if flag else s.get("b")
   s.obs["a"].append("later")
   println(o, s.obs)
}
'''
    P['cond_list_mutated'] = P['cond_list_let'].replace('   let const o', '   let o').replace('   s.obs["a"]', '   o[0] += "!"\n   o[0] += "!"\n   s.obs["a"]')
    P['cond_elem'] = '''#mode=strict
define function main() -> None: {
   let lines : list[str] = []
   let n : int = 3
   lines.append("~ enum" if n === 0 else f"~ enum {n}")
   lines.append("a" if n === 3 else "b")
   println(lines)
}
'''
    P['cond_elem_mutated'] = P['cond_elem'].replace('   println(lines)', '   lines[0] += "!"\n   lines[0] += "!"\n   println(lines)')
    P['field_init_param'] = '''#mode=strict
define class H: {
   #public:
      define function __construct__(a: list[str]) -> object: { let self.a : list[str] = a }
   #protected:
   #private:
}
define function main() -> None: {
   let w : list[str] = ["x", "y"]
   let h : H = H(w)
   w[0] = "q"
   w.append("z")
   println(h.a, w)
}
'''
    P['field_init_param_inplace'] = P['field_init_param'].replace('   w[0] = "q"', '   w[0] += "q"\n   w[0] += "q"')
    P['field_init_call'] = '''#mode=strict
define function mask(const tc: list[str]) -> list[str]: {
   let out : list[str] = []
   for const c in tc do: { out.append(c) }
   out[0] = " "
   return out
}
define class H: {
   #public:
      define function __construct__(const text: str) -> object: {
         let self.tc : list[str] = text.chars()
         let self.mc : list[str] = mask(self.tc)
      }
   #protected:
   #private:
}
define function main() -> None: {
   let h : H = H("abc")
   h.tc[1] = "Z"
   println(h.tc, h.mc)
}
'''
    return P
progs = {}
for tn in T:
    for sc in ('const_other', 'boxed_other', 'const_global', 'none'):
        for op in ('change', 'return', 'store', 'param', 'twice'):
            if sc == 'const_global' and op in ('change', 'twice', 'store'): continue
            progs[f'{tn}_{sc}_{op}'] = mk(tn, sc, op)
progs.update(cond_progs())
os.makedirs(OUT, exist_ok=True)
for f in os.listdir(OUT):
    p = os.path.join(OUT, f)
    if os.path.isfile(p) or os.path.islink(p): os.remove(p)
for n, src in progs.items(): open(os.path.join(OUT, n + '.ymm'), 'w').write(src)
refused, static = {}, set()
for n in progs:
    r = subprocess.run([Y, '--emit-cpp', '--strict-report', os.path.join(OUT, n + '.ymm'), '-o', '/dev/null'], capture_output=True, text=True, stdin=subprocess.DEVNULL)
    o = r.stdout + r.stderr
    if 'could not compile' in o: static.add(n); continue
    m = re.search(r'^strict-native: (.*)$', o, re.M)
    if not m or m.group(1) != 'yes': refused[n] = m.group(1) if m else 'no report'
nd = os.path.join(OUT, 'native_only'); os.makedirs(nd, exist_ok=True)
for f in os.listdir(nd): os.remove(os.path.join(nd, f))
for n in progs:
    if n not in refused and n not in static: os.symlink(os.path.join(OUT, n + '.ymm'), os.path.join(nd, n + '.ymm'))
js = os.path.join(OUT, 'result.json')
subprocess.run([sys.executable, os.path.join(os.path.dirname(os.path.abspath(__file__)), 'transpile_check.py'), '--ymm', Y, '--strict', '--native', '-j', J, '--json', js, nd], capture_output=True, text=True)
bad = {os.path.basename(r['path'])[:-4]: (r.get('class'), r.get('detail', '')[:200]) for r in json.load(open(js))['programs'] if r.get('class') != 'pass'}
tot = len(progs); print('programs %d: match %d, refused %d, differ %d, static %d' % (tot, tot - len(refused) - len(static) - len(bad), len(refused), len(bad), len(static)))
for n, r in sorted(refused.items()): print('REFUSED', n, r)
for n, r in bad.items(): print('DIFFER', n, r)
