#!/usr/bin/env python3
"""const_pairs.py <ymm> <out folder> [v]: writes programs that reach the elements of a `const` list / dict through a call, a return, a copy or a field and change them,
each once with a `let const` argument and once with a plain one, and says where the VM treats the two differently (none: the parameter makes both const).
Then: scripts/transpile_check.py --ymm <ymm> --strict <out folder> compares the native programs with the VM."""
import os
import subprocess,sys,re
Y=sys.argv[1]
P='''#mode=strict
define class P: {
   #public:
      define function __construct__(n: int) -> object: { let self.n: int = n }
      define function bump() -> None: { self.n += 1 }
   #protected:
   #private:
}
define class Hold: {
   #public:
      define function __construct__(const v: %T%) -> object: { let self.v: %T% = v }
   #protected:
   #private:
}
'''
T={'LL':('list[list[int]]','[[1], [2]]','list[int]','.append(9)'),'LP':('list[P]','[P(1), P(5)]','P','.bump()'),'LS':('list[str]','["a", "b"]','str','.upper()'),
   'DL':('dict[str, list[int]]','{"k" : [1]}','list[int]','.append(9)'),'DP':('dict[str, P]','{"k" : P(3)}','P','.bump()'),'DS':('dict[str, str]','{"k" : "v"}','str','.upper()')}
T['LLL']=('list[list[list[int]]]','[[[1]], [[2]]]','list[list[int]]','[0].append(9)')
T['TL']=('tuple[list[int], int]','([1], 2)','list[int]','.append(9)')
def show(t,x): return {'P':f'{x}.n'}.get(t,x)
progs={}
for k,(t,lit,e,mut) in T.items():
    i='0' if k[0] in 'LT' else '"k"'
    ops={
     'ret_elem':(f'define function f(const xs: {t}) -> {e}: {{ return xs[{i}] }}\n',f'let r: {e} = f(a)\nr{mut}\nprintln({show(e,"r")}, {show(e,f"a[{i}]")})'),
     'ret_all':(f'define function f(const xs: {t}) -> {t}: {{ return xs }}\n',f'let r: {t} = f(a)\nr[{i}]{mut}\nprintln({show(e,f"r[{i}]")}, {show(e,f"a[{i}]")})'),
     'let_all':(f'define function f(const xs: {t}) -> None: {{\n let r: {t} = xs\n r[{i}]{mut}\n println({show(e,f"r[{i}]")}, {show(e,f"xs[{i}]")})\n}}\n',f'f(a)\nprintln({show(e,f"a[{i}]")})'),
     'hold':(f'define function f(const xs: {t}) -> Hold: {{ return Hold(xs) }}\n',f'let h: Hold = f(a)\nh.v[{i}]{mut}\nprintln({show(e,f"h.v[{i}]")}, {show(e,f"a[{i}]")})'),
     'store_elem':(f'define function f(const xs: {t}) -> list[{e}]: {{\n let o: list[{e}] = []\n o.append(xs[{i}])\n return o\n}}\n',f'let r: list[{e}] = f(a)\nr[0]{mut}\nprintln({show(e,"r[0]")}, {show(e,f"a[{i}]")})'),
     'pass_plain':(f'define function h(ys: {e}) -> None: {{\n ys{mut}\n println({show(e,"ys")})\n}}\ndefine function f(const xs: {t}) -> None: {{ h(xs[{i}]) }}\n',f'f(a)\nprintln({show(e,f"a[{i}]")})'),
     'pass_all_plain':(f'define function h(ys: {t}) -> None: {{\n ys[{i}]{mut}\n println({show(e,f"ys[{i}]")})\n}}\ndefine function f(const xs: {t}) -> None: {{ h(xs) }}\n',f'f(a)\nprintln({show(e,f"a[{i}]")})'),
     'deep':(f'define function f(const xs: {t}) -> None: {{\n let r: {t} = $xs\n r[{i}]{mut}\n println({show(e,f"r[{i}]")}, {show(e,f"xs[{i}]")})\n}}\n','f(a)'),
    }
    S=lambda x: show(e,x)
    ops.update({
     'loopvar':(f'define function f(const xs: {t}) -> None: {{\n for v in xs{"" if k[0] in "LT" else ".values()"} do: {{\n  v{mut}\n }}\n println({S(f"xs[{i}]")})\n}}\n','f(a)\nprintln('+S(f"a[{i}]")+')'),
     'local_elem':(f'define function f(const xs: {t}) -> None: {{\n let e: {e} = xs[{i}]\n e{mut}\n println({S("e")}, {S(f"xs[{i}]")})\n}}\n','f(a)'),
     'two_fns':(f'define function g(const xs: {t}) -> {t}: {{ return xs }}\ndefine function f(const xs: {t}) -> {t}: {{ return g(xs) }}\n',f'let r: {t} = f(a)\nr[{i}]{mut}\nprintln({S(f"r[{i}]")}, {S(f"a[{i}]")})'),
     'method_param':(f'define class W: {{\n   #public:\n      define function take(ys: {t}) -> None: {{\n         ys[{i}]{mut}\n         println({S(f"ys[{i}]")})\n      }}\n   #protected:\n   #private:\n}}\ndefine function f(const xs: {t}) -> None: {{\n let w: W = W()\n w.take(xs)\n}}\n',f'f(a)\nprintln({S(f"a[{i}]")})'),
     'named_arg':(f'define function h(k: int, ys: {t}) -> None: {{\n ys[{i}]{mut}\n println({S(f"ys[{i}]")})\n}}\ndefine function f(const xs: {t}) -> None: {{ h(1, %ys = xs) }}\n',f'f(a)\nprintln({S(f"a[{i}]")})'),
     'default_arg':(f'define function h(ys: {t}, k: int = 3) -> None: {{\n ys[{i}]{mut}\n println({S(f"ys[{i}]")}, k)\n}}\ndefine function f(const xs: {t}) -> None: {{ h(xs) }}\n',f'f(a)\nprintln({S(f"a[{i}]")})'),
     'lambda_param':(f'define function f(const xs: {t}) -> None: {{\n let g := define lambda function(ys: {t}) -> None: {{ ys[{i}]{mut} }}\n g(xs)\n println({S(f"xs[{i}]")})\n}}\n',f'f(a)\nprintln({S(f"a[{i}]")})'),
     'ctor_param':(f'define class Keep: {{\n   #public:\n      define function __construct__(ys: {t}) -> object: {{\n         ys[{i}]{mut}\n         println({S(f"ys[{i}]")})\n      }}\n   #protected:\n   #private:\n}}\ndefine function f(const xs: {t}) -> None: {{ let k: Keep = Keep(xs) }}\n',f'f(a)\nprintln({S(f"a[{i}]")})'),
     'let_twice':(f'define function f(const xs: {t}) -> None: {{\n let r: {t} = xs\n let q: {t} = r\n q[{i}]{mut}\n println({S(f"q[{i}]")}, {S(f"xs[{i}]")})\n}}\n','f(a)'),
    })
    for o,(fn,body) in ops.items():
        for c in ('const','plain'):
            b=body.replace('\n','\n   ')
            decl='let const a' if c=='const' else 'let a'
            progs[(k,o,c)]=(P if o=='hold' else P[:P.index('define class Hold')]).replace('%T%',t)+fn+f'define function main() -> None: {{\n   {decl}: {t} = {lit}\n   try: {{\n   {b}\n   }} catch Error as e do: {{ println(e.message) }}\n}}\n'
os.makedirs(sys.argv[2],exist_ok=True)
res={}
for key,p in progs.items():
    n=sys.argv[2]+'/'+'_'.join(key)+'.ymm'; open(n,'w').write(p)
    q=subprocess.run([Y,'--quiet',n],capture_output=True,text=True,timeout=20)
    o=q.stdout+''.join(l+'\n' for l in q.stderr.splitlines() if l.startswith('error'))
    res[key]=re.sub(r'_(const|plain)','',o)
d=0
for (k,o,c) in progs:
    if c=='const':
        x,y=res[(k,o,'const')],res[(k,o,'plain')]
        if x!=y: d+=1; print('DIFF',k,o,'\n  const:',x.strip()[:300],'\n  plain:',y.strip()[:300])
        elif len(sys.argv)>3: print('same',k,o,x.strip()[:90].replace('\n',' | '))
print(len(progs)//2,'pairs',d,'differ')
