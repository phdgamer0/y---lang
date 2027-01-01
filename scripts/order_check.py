#!/usr/bin/env python3
"""Which operand is evaluated first? Every place that takes two operands (operators, literals, calls, methods, indexes, slices, stores, ...) gets two operands that each raise
an error of their own, some of them after printing. The VM's error is the one of the operand it evaluates first; strict native code must raise the same one (C++ leaves the
order of the arguments of a call open).

    scripts/order_check.py --ymm build/inst/ymm [--out DIR] [-j N] [--sample FILE]

About 3300 cases, one minute. Cases the strict backend refuses are left out and counted. --sample writes one program with two cases of every place (a test)."""
import argparse, collections, os, re, subprocess, sys, tempfile
from concurrent.futures import ThreadPoolExecutor
ap=argparse.ArgumentParser(); ap.add_argument("--ymm",required=True); ap.add_argument("--out"); ap.add_argument("-j",type=int,default=6); ap.add_argument("--sample")
opt=ap.parse_args(); OUT,Y=opt.out or tempfile.mkdtemp(prefix="order_"),os.path.abspath(opt.ymm); os.makedirs(OUT,exist_ok=True)
# leaves that raise, by type: (text, what)
I=["xs[9]","(7 // z)","(7 % z)","d[\"q\"]","length(xs[0..2..z])","bi(1)","ob.f[8]","tw[5][0]"]
F=["fs[9]","(1.5 / fz)","fd[\"q\"]","bf(1)"]
S=["ss[9]","\"abc\"[7]","\"abc\"[0..2..z]","sd[\"q\"]","bs(1)"]
L=["tw[7]","xs[0..2..z]","ld[\"q\"]","bl(1)"]
B=["bb[9]","(xs[8] > 1)","(7 // z === 1)","bbool(1)"]
ST=["sets[9]","bset(1)"]; D=["dicts[9]","bdict(1)"]
O=["obs[9]","bobj(1)"]
def pairs(a,b):
    for x in a:
        for y in b:
            if x!=y: yield x,y
def P(t): return f"println({t})"
T=[]
def add(tag,fmt,a,b,lim=14):
    ps=list(pairs(a,b)); step=max(1,len(ps)//lim)
    for x,y in ps[::step]: T.append((tag,fmt.replace("A",x).replace("B",y)))
for op in ("+","-","*","//","%","&&","||","^^","<<","**","===","<",">="): add("int"+op,P(f"(A {op} B)"),I,I)
for op in ("+","-","*","/","===","<"): add("flt"+op,P(f"(A {op} B)"),F,F); add("mix"+op,P(f"(A {op} B)"),I,F,6); add("mix2"+op,P(f"(A {op} B)"),F,I,6)
for op in ("+","===","<"): add("str"+op,P(f"(A {op} B)"),S,S)
for op in ("+","==="): add("list"+op,P(f"(A {op} B)"),L,L)
add("strmul",P("(A * B)"),S,I); add("listmul",P("(A * B)"),L,I); add("list1mul",P("([A] * B)"),I,I); add("isin",P("(A is in B)"),I,L); add("isinset",P("(A is in B)"),I,ST); add("isindict",P("(A is in B)"),S,D); add("isinstr",P("(A is in B)"),S,S); add("isinlit",P("(A is in [B, 3])"),I,I); add("isintup",P("(A is in (B, 3))"),I,I)
for op in ("and","or"): add("bool"+op,P(f"(A {op} B)"),B,B)
for op in ("|","&"): add("set"+op,P(f"(A {op} B)"),ST,ST)
add("listlit",P("[A, B]"),I,I); add("strlist",P("[A, B]"),S,S); add("tup",P("(A, B)"),I,S); add("tup2",P("(A, B)"),S,F); add("setlit",P("set([A, B])"),I,I); add("setlit2",P("{A, B}"),I,I); add("dictlit",P("{A: B}"),S,I); add("dictlit2",P("{\"a\": A, \"b\": B}"),I,I); add("nest",P("[[A], [B]]"),I,I)
add("fstr",P("f\"{A} {B}\""),I,S); add("fstr2",P("f\"{A:>4}|{B:.2f}\""),I,F); add("print2",P("A, B"),S,I); add("concat3",P("\"a\" + A + \"b\" + string(B)"),S,I)
add("call2",P("add2(A, B)"),I,I); add("callsi",P("mix3(A, B, 1)"),S,I); add("calllist",P("two(A, B)"),L,L); add("method",P("ob.m(A, B)"),I,I); add("ctor",P("Ob(A, B).g"),I,L); add("methrecv",P("obs[9].m(A, B)"),["1"],I)
add("max",P("max(A, B)"),I,I); add("min",P("min(A, B)"),F,F); add("max3",P("max(1, A, B)"),I,I); add("pow",P("Math.Pow(A, B)"),F,F); add("hyp",P("Math.Hypot(A, B)"),F,F); add("round",P("round(A, B)"),F,I)
add("index",P("A[B]"),["tw[7]","ld[\"q\"]","bl(1)","xs[0..2..z]"],I); add("strindex",P("A[B]"),S,I); add("slice",P("xs[A..B]"),I,I); add("slicebase",P("A[B..3]"),L,I); add("range",P("list(range(A, B))"),I,I); add("tern",P("(A if B else 1)"),I,B); add("cmpchain",P("(A < B and B < A)"),I,I)
add("dictidx",P("dl[A][B]"),S,I); add("twidx",P("tw[A][B]"),I,I); add("vec",P("<A, B>"),I,I); add("replace",P("ss[0].replaced(A, B)"),S,S); add("find",P("A.find(B)"),S,S); add("join",P("A.join(B)"),S,["bsl(1)","ssl[9]"]); add("get",P("d.get(A, B)"),S,I)
add("store","xs[A] = B",I,I); add("store2","tw[A][0] = B",I,I); add("store3","tw[0][A] = B",I,I); add("storedict","d[A] = B",S,I); add("storelist","tw[A] = B",I,L); add("storestr","ss[A] = B",I,S); add("compound","xs[A] += B",I,I); add("compdict","d[A] += B",S,I); add("compstr","ss[A] += B",I,S); add("field","obs[A].g = B",I,I); add("fieldidx","ob.f[A] = B",I,I); add("compfield","obs[A].g += B",I,I)
add("append","tw[A].append(B)",I,I); add("insert","xs.insert(A, B)",I,I); add("extend","tw[A].extend(B)",I,L); add("multi","xs[A], xs[0] = B, 1",I,I); add("multi2","xs[0], xs[1] = A, B",I,I); add("let2","let p, q = A, B",I,I); add("addset","sets[A].add(B)",I,I); add("dictmeth","dicts[A][\"k\"] = B",I,I); add("push","dl[A].append(B)",S,I)
add("throw","throw ValueError(A + string(B))",S,I); add("forr","for const _i in A..B do: { println(0) }",I,I); add("fors","for const _i in 0..A..B do: { println(0) }",I,I); add("switch","switch A: { case 1 then do: { println(1) } default do: { println(B) } }",I,I); add("ret",P("pairof(A, B)"),I,I)

G2=["obs[9].g","dicts[9][\"k\"]","obs[bi(1)].g","ob.m(xs[9], 1)","g3[9][0][0]","g3[0][9][0]","rows[9][0]","ord(ss[9])","int(ss[0])","min(xs[0..2..z])","max(xs[5..6])","xs.index(77)","dl[\"q\"].length()","ssl[7].length()"]
I2=I+G2
for op in ("+","-","//","&&","<","==="): add("int2"+op,P(f"(A {op} B)"),I2,G2,24)
add("rowstore","ssl[A][B] = \"x\"",I2,I2,30); add("rowstore2","ssl[A][0] = B",I2,S,30); add("rowstore3","ssl[0][A] = B",I2,S,20); add("rowcomp","ssl[A][0] += B",I2,S,30); add("g3store","g3[A][0][0] = B",I2,I2,30); add("g3store2","g3[A][B][0] = 1",I2,I2,30); add("g3store3","g3[0][A][B] = 1",I2,I2,30); add("g3store4","g3[A][0] = B",I2,L,20); add("g3read",P("g3[A][B][0]"),I2,I2,30); add("g3read2",P("g3[0][A][B]"),I2,I2,30)
add("i32store","i32s[A][0] = int32(B)",I2,I2,20); add("i32store2","i32s[0][A] = int32(B)",I2,I2,20); add("i32read",P("i32s[A][B]"),I2,I2,20); add("i32add",P("(int32(A) + int32(B))"),I2,I2,20); add("i32comp","i32s[A][0] += int32(B)",I2,I2,20)
add("objstore","olist[A][0] = B",I2,O,20); add("objstore2","olist[0][A] = B",I2,O,20); add("objread",P("olist[A][B].g"),I2,I2,20); add("objins","olist[A].insert(B, Ob(1, [1]))",I2,I2,20); add("objins2","olist[A].insert(0, B)",I2,O,20); add("objins3","olist[0].insert(A, B)",I2,O,20); add("rowins","ssl[A].insert(B, \"x\")",I2,I2,20); add("rowins2","ssl[A].insert(0, B)",I2,S,20); add("g3ins","g3[0].insert(A, B)",I2,L,20); add("g3ins2","g3[A].insert(0, B)",I2,L,20); add("g3app","g3[A].append(B)",I2,L,20)
add("count",P("tw[A].count(B)"),I2,I2,16); add("idxof",P("tw[A].index(B)"),I2,I2,16); add("contains",P("tw[A].contains(B)"),I2,I2,16); add("removeat","tw[A].remove(B)",I2,I2,16); add("pop","tw[A].pop(B)",I2,I2,16); add("lget",P("tw[A].get(B)"),I2,I2,16); add("lget2",P("xs.get(A, B)"),I2,I2,16); add("take",P("tw[A].take(B)"),I2,I2,10); add("drop",P("tw[A].drop(B)"),I2,I2,10); add("lslice",P("tw[A][0..B]"),I2,I2,16); add("lslice2",P("tw[A][0..2..B]"),I2,I2,16); add("lslice3",P("xs[0..A..B]"),I2,I2,16); add("lsliceT",P("xs[A:B]"),I2,I2,16); add("lsliceT2",P("tw[A][B:2]"),I2,I2,16); add("lsliceT3",P("tw[A][:B]"),I2,I2,16); add("sslice",P("ss[A][0..B]"),I2,I2,16); add("sslice2",P("ss[A][B:1]"),I2,I2,16); add("sslice3",P("A[0:B]"),S,I2,16)
add("startsw",P("A.startswith(B)"),S,S); add("contsw",P("A.contains(B)"),S,S); add("rfind",P("A.rfind(B)"),S,S); add("scount",P("A.count(B)"),S,S); add("split",P("A.split(B)"),S,S); add("repl2",P("A.replaced(B, \"x\")"),S,S); add("repl3",P("A.replaced(\"x\", B)"),S,S); add("strip",P("A.trimmed(B)"),S,S,6); add("rjust",P("A.rjust(B)"),S,I2,10); add("rjust2",P("A.rjust(3, B)"),S,S,10); add("ljust",P("A.ljust(B, \"x\")"),S,I2,10); add("repeat",P("A.repeat(B)"),S,I2,10); add("join1",P("ssl[A].join(B)"),I2,S,20)
add("dget",P("dicts[A].get(\"a\", B)"),I2,I2,16); add("dhas",P("dicts[A].has_key(B)"),I2,S,16); add("dread",P("dicts[A][B]"),I2,S,16); add("dfield","obs[A].dm[B] = 1",I2,S,16); add("dfield2","obs[A].dm[\"k\"] = B",I2,I2,16); add("dfield3","ob.dm[A] = B",S,I2,16); add("dfield4","ob.dm[A] += B",S,I2,16); add("dfread",P("obs[A].dm[B]"),I2,S,16); add("dlstore","dl[A][B] = 1",S,I2,16); add("dlstore2","dl[A][0] = B",S,I2,16); add("dpop",P("d.pop(A, B)"),S,I2,8)
add("sadd2","sets[0].add(A + B)",I2,I2,8); add("shas",P("(A is in sets[B])"),I2,I2,16); add("ladd2",P("([1, A] + B)"),I,L,10); add("tern2",P("(A if xs[B] > 1 else 2)"),I2,I2,12); add("not2",P("(not (A > 1) and B > 2)"),I2,I2,12)
add("fieldstore","obs[A].f[B] = 1",I2,I2,24); add("fieldstore2","obs[A].f[0] = B",I2,I2,24); add("fieldstore3","obs[A].f = B",I2,L,24); add("fieldcomp","obs[A].f[0] += B",I2,I2,24); add("fieldapp","obs[A].f.append(B)",I2,I2,24); add("fieldread",P("obs[A].f[B]"),I2,I2,24); add("fieldins","obs[A].f.insert(B, 1)",I2,I2,24); add("fieldins2","obs[A].f.insert(0, B)",I2,I2,24); add("meth3",P("obs[A].m(B, 1)"),I2,I2,24); add("meth4",P("obs[A].m(1, B)"),I2,I2,24)
add("vecadd",P("(<A, 1> + <B, 2>)"),I,I); add("vecdot",P("(<A, 1> * B)"),I,I); add("vecidx",P("<1, 2, A>[B]"),I,I); add("minl",P("min(tw[A]) + B"),I2,I2,16); add("sum2",P("sum(tw[A]) - B"),I2,I2,16); add("sorted",P("(tw[A].sorted() + tw[B])"),I2,I2,16); add("ordch",P("ord(ss[A]) - B"),I2,I2,16); add("substr2",P("(ss[A][0] + ss[B][0])"),I2,I2,16); add("cmpch",P("(ss[A][0] === ss[B][0])"),I2,I2,24); add("cmpch2",P("(A[xs[9]] === B[0])"),S,S,16); add("cmpch3",P("(A[0] === B[xs[9]])"),S,S,16); add("floor",P("(float(A) / B)"),I2,F,16); add("clamp",P("clampi(A, B, 3)"),I2,I2,16); add("lam",P("fun(A, B)"),I,I,16); add("gen",P("pick(A, B)"),I2,I2,16); add("dflt",P("dfl(A, %c = B)"),I2,I2,16); add("del","delete tw[A][B]",I2,I2,24); add("del2","delete xs[A]",I2,["1"],6); add("del3","delete dicts[A][B]",I2,S,16); add("del4","delete dl[A][B]",S,I2,16); add("del5","delete obs[A].f[B]",I2,I2,16); add("incs","xs[A]++",I2,["1"],10); add("inc2","tw[A][B]++",I2,I2,24); add("step","for const _i in range(A, 5, B) do: { println(0) }",I2,I2,16); add("print3","println(A, 1, B)",S,I2,16); add("fmt",P("f\"{ss[A]}{B}\""),I2,I2,16); add("strrep",P("(ss[A] * B)"),I2,I2,16); add("isl",P("(tw[A] === B)"),I2,L,16); add("isl2",P("(tw[A] is tw[B])"),I2,I2,10)
HEAD='''#mode=strict
import Math
define class Ob: {
	#protected:
	#private:
	#public:
		define function __construct__(const g: int, const f: list[int]) -> object: {
			let self.g: int = g
			let self.f: list[int] = $f
			let self.dm: dict[str, int] = {"a": 1}
		}
		define function m(const a: int, const b: int) -> int: { return a - b + self.g }
}
define function bi(const n: int) -> int: { println("bi") throw ValueError("bi" + string(n)) }
define function bf(const n: int) -> float: { println("bf") throw ValueError("bf" + string(n)) }
define function bs(const n: int) -> str: { println("bs") throw ValueError("bs" + string(n)) }
define function bl(const n: int) -> list[int]: { println("bl") throw ValueError("bl" + string(n)) }
define function bsl(const n: int) -> list[str]: { println("bsl") throw ValueError("bsl" + string(n)) }
define function bbool(const n: int) -> bool: { println("bb") throw ValueError("bb" + string(n)) }
define function bset(const n: int) -> set[int]: { println("bset") throw ValueError("bset" + string(n)) }
define function bdict(const n: int) -> dict[str, int]: { println("bdict") throw ValueError("bdict" + string(n)) }
define function bobj(const n: int) -> Ob: { println("bobj") throw ValueError("bobj" + string(n)) }
define function clampi(const a: int, const b: int, const c: int) -> int: { return a + b * c }
define function dfl(const a: int, const b: int = 2, const c: int = 3) -> int: { return a + b * c }
define function pick[T](const a: T, const _b: T) -> T: { return a }
define function add2(const a: int, const b: int) -> int: { return a - b }
define function pairof(const a: int, const b: int) -> tuple[int, int]: { return (a, b) }
define function mix3(const a: str, const b: int, const c: int) -> str: { return a + string(b - c) }
define function two(const a: list[int], const b: list[int]) -> int: { return length(a) - length(b) }
'''
def prog(ts):
    out=[HEAD.rstrip("\n")]; fn=[]
    for k in range(0,len(ts),40):
        fn.append(f"t{k}")
        out.append(f'define function t{k}(xs: list[int], fs: list[float], ss: list[str], bb: list[bool], tw: list[list[int]], d: dict[str, int], fd: dict[str, float], sd: dict[str, str], ld: dict[str, list[int]], dl: dict[str, list[int]], sets: list[set[int]], dicts: list[dict[str, int]], ob: Ob, obs: list[Ob], ssl: list[list[str]], z: int, fz: float, g3: list[list[list[int]]], rows: list[list[int]], i32s: list[list[int32]], olist: list[list[Ob]], fun: function[(int, int) -> int]) -> None: {{')
        for i,(tag,c) in enumerate(ts[k:k+40]): out.append(f'\ttry: {{ {c} }} catch Error as e do: {{ println("{tag}", e.__class_name__, e.message) }}')
        out.append("}")
    out.append("define function main() -> None: {")
    for f in fn: out.append(f'\t{f}([1, 2, 3], [1.5, 2.5], ["ab", "cd"], [true, false], [[1, 2], [3]], {{"a": 1}}, {{"a": 1.5}}, {{"a": "x"}}, {{"a": [1]}}, {{"a": [1]}}, [{{1, 2}}], [{{"a": 1}}], Ob(1, [1, 2]), [Ob(2, [3])], [["a"]], 0, 0.0, [[[1]]], [[1]], [[int32(1)]], [[Ob(3, [4])]], add2)')
    out.append("}"); return "\n".join(out)+"\n"
def check(ts,name):
    p=f"{OUT}/{name}.ymm"; bad=[]
    while ts:
        src=prog(ts); open(p,"w").write(src); L=src.split("\n")
        r=subprocess.run([Y,"--emit-cpp","--strict-report",os.path.basename(p),"-o",name+".cpp"],cwd=OUT,capture_output=True,text=True); t=r.stdout+r.stderr
        ln=set(int(m) for m in re.findall(r"^\s*--> [^\n:]*:(\d+):",t,re.M)) if r.returncode or "error" in t.split("strict-native")[0] else set()
        m=re.search(r"^strict-native: no: (.*?) at (\d+):",t,re.M)
        why="checker"
        if m: ln={int(m.group(2))}; why=m.group(1)
        if re.search(r"^strict-native: yes",t,re.M): return p,bad,src
        gone=[L[n-1] for n in ln if n-1<len(L)]
        k=[x for x in ts if any(x[1] in g and f'"{x[0]}"' in g for g in gone)]
        if not k: print(name,"stuck:",t[:600]); return None,bad,src
        for x in k: bad.append((x,why)); ts.remove(x)
    return None,bad,""
PRINTED={"bi","bf","bs","bl","bsl","bb","bset","bdict","bobj"}
def cut(t): # one entry per case: what the operands printed, then the line of the case
    out,cur=[],[]
    for l in t.split("\n")[:-1]:
        cur.append(l)
        if l not in PRINTED: out.append(cur); cur=[]
    return out
def compare(name):
    p,b=f"{OUT}/{name}.ymm",f"{OUT}/{name}.bin"
    vm=subprocess.run([Y,"--quiet",p],capture_output=True,text=True).stdout
    r=subprocess.run([Y,"-t","--quiet",p,"-o",b],capture_output=True,text=True,env=dict(os.environ,YMM_NO_FALLBACK="1"))
    if r.returncode: return 0,[f"{name}: does not build: "+(r.stdout+r.stderr)[-400:]]
    v,n=cut(vm),cut(subprocess.run([b],capture_output=True,text=True).stdout); os.remove(b)
    src=[re.sub(r"^\ttry: \{ (.*) \} catch.*",r"\1",l.rstrip("\n")) for l in open(p) if l.startswith("\ttry:")]
    bad=[f"{c}\n    VM:     {x}\n    native: {y}" for c,x,y in zip(src,v,n) if x!=y]
    if not len(src)==len(v)==len(n): bad.append(f"{name}: {len(src)} cases, {len(v)} answers of the VM, {len(n)} native")
    return len(src),bad
if opt.sample:
    by=collections.defaultdict(list)
    for t in T: by[t[0]].append(t)
    p,_,src=check([c for v in by.values() for c in (v[1::max(1,len(v)//2)][:2] or v)],"sample")
    open(opt.sample,"w").write(src); sys.exit(p is None)
tags=list(dict.fromkeys(t for t,_ in T)); groups=[set(tags[i::24]) for i in range(24)]
with ThreadPoolExecutor(opt.j) as ex:
    left=collections.Counter(why[:110] for _,bad,_ in ex.map(lambda g:check([t for t in T if t[0] in groups[g]],f"o{g}"),range(24)) for _,why in bad)
    res=list(ex.map(compare,[f"o{i}" for i in range(24)]))
for _,bad in res:
    for b in bad: print(b)
for why,n in left.most_common(): print(f"  left out {n:4}  {why}")
bad=sum(len(b) for _,b in res); print(f"{sum(n for n,_ in res)} cases compared, {sum(left.values())} left out, {bad} different"); sys.exit(bad>0)
