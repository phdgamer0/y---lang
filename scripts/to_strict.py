#!/usr/bin/env python3
"""Move a dynamic y-- program to `#mode=strict` with the types read from a traced run.

The VM is the oracle: a copy of the program is instrumented (every parameter, every `return`, every `let x = ...`, every
`let self.f = ...`, every `append` / `add` / `d[k] = v` reports the type of the value it saw), run on the VM, and the observed types
are written into the program: `-> T` on functions, `: T` on parameters, `let x: T = ...`, `let self.f: T = ...`.
A place that held several types gets a union when the checker allows one (`T | None`, a common base class), else it is left
untyped (the checker then reports it). Nothing is invented: a function that was never called keeps what it had, except `-> None`
when no `return value` is in it.

usage: scripts/to_strict.py FILE.ymm [-o OUT.ymm]              convert one file (runs the VM on a traced copy)
       scripts/to_strict.py --check DIR_OR_FILE...             convert every file, report: checker, same output on the VM, histogram
Both need a ymm binary (--ymm, default build/release/ymm). A program that needs input gets an empty stdin.
"""
import argparse, collections, os, re, subprocess, sys, tempfile, threading
LAST_HINTS = {}

HERE = os.path.dirname(os.path.abspath(__file__))
TRACE_MARK = "\x01T|"

# ---------------------------------------------------------------- lexical helpers
def mask(t):
    """Same length as t: contents of strings and comments are blanks (newlines kept)."""
    out = list(t)
    i, n = 0, len(t)
    while i < n:
        c = t[i]
        if c in "\"'":
            j = i + 1
            while j < n and t[j] != c and t[j] != "\n":
                if t[j] == "\\":
                    j += 1
                j += 1
            for k in range(i + 1, min(j, n)):
                out[k] = " "
            i = j + 1
        elif c == "`":
            j = t.find("`", i + 1)
            j = n - 1 if j < 0 else j
            for k in range(i, j + 1):
                if t[k] != "\n":
                    out[k] = " "
            i = j + 1
        elif c == "~" and (i + 1 >= n or t[i + 1] in " \t\n~") and (i == 0 or t[i - 1] in " \t\n"):
            j = t.find("\n", i)
            j = n if j < 0 else j
            for k in range(i, j):
                out[k] = " "
            i = j
        else:
            i += 1
    return "".join(out)

def match(m, i, o, c):
    """index of the bracket closing the one at m[i]"""
    d = 0
    for j in range(i, len(m)):
        if m[j] == o:
            d += 1
        elif m[j] == c:
            d -= 1
            if d == 0:
                return j
    return -1

INFIX = {"if", "else", "elif", "and", "or", "is", "in", "not", "for", "then", "do", "as", "to", "step", "inherits", "omit", "unless", "define", "lambda", "function", "cached", "static", "const"}
WORD = re.compile(r"[A-Za-z_]\w*")

def expr_end(m, i):
    """end of the expression starting at i: stops at a newline, `;`, an unbalanced closer, or (at depth 0) where a new
    statement starts on the same line (an operand, blanks, then a word that is not an infix word)"""
    d = 0
    n = len(m)
    j = i
    while j < n:
        c = m[j]
        if c in "([{":
            d += 1
        elif c in ")]}":
            if d == 0:
                return j
            d -= 1
        elif c == "\n" and d == 0:
            return j
        elif c == ";" and d == 0:
            return j
        elif d == 0 and c in " \t" and j > i:
            pc = m[j - 1]
            if pc.isalnum() or pc in "_)]}\"'":
                k = j
                while k < n and m[k] in " \t":
                    k += 1
                w = WORD.match(m, k)
                if w and w.group(0) not in INFIX:
                    pw = re.search(r"([A-Za-z_]\w*)$", m[i:j])
                    if not (pw and pw.group(1) in INFIX):
                        return j
        j += 1
    return n

def trim(m, s, e):
    return s + len(m[s:e].rstrip())

def split_top(m, s, e, sep=","):
    parts, d, last = [], 0, s
    for j in range(s, e):
        c = m[j]
        if c in "([{":
            d += 1
        elif c in ")]}":
            d -= 1
        elif c == sep and d == 0:
            parts.append((last, j))
            last = j + 1
    parts.append((last, e))
    return parts

FUNC = re.compile(r"\bdefine\s+((?:(?:private|public|protected|static|const|cached|override|final)\s+)*)function\s+(\w+)\s*\(")
LAMBDA = re.compile(r"\bdefine\s+lambda\s+function\s*\(")
CLASS = re.compile(r"\bdefine\s+class\s+(\w+)\s*:\s*(?:inherits\s+([\w.,\s]+?)\s*:\s*)?\{")
LET = re.compile(r"\blet\s+((?:(?:const|private|public|protected|static)\s+)*)([A-Za-z_][\w.]*(?:\s*,\s*[A-Za-z_][\w.]*)*)\s*=(?![=>])")
PARAM = re.compile(r"^(\*{0,2}|@|\$)\s*(const\s+)?(\w+)\s*(:\s*(.+?))?\s*(=\s*(.+))?$", re.S)

class Func:
    pass

def header(t, m, f, po, classes):
    pc = match(m, po, "(", ")")
    f.po, f.pc = po, pc
    bo = m.find("{", pc)
    f.bo = bo
    f.bc = match(m, bo, "{", "}")
    tail = m[pc + 1:bo]
    mt = re.match(r"^\s*(->\s*(.*?))?\s*:\s*$", tail, re.S)
    f.tail = (pc + 1, bo)
    f.ret = mt.group(2) if mt and mt.group(1) else None
    f.hasret = bool(mt and mt.group(1))
    f.cls = None
    for c in classes:
        if c[2] < f.start < c[3]:
            f.cls = c[0]
    f.params = []
    for (s, e) in split_top(m, po + 1, pc):
        if not m[s:e].strip():
            continue
        p = PARAM.match(t[s:e].strip())
        if p:
            f.params.append((s, e, p.group(1), p.group(3), p.group(5), p.group(7)))
        else:
            f.params.append((s, e, None, None, None, None))
    f.returns = []
    f.ret_spans = []

def parse(t, m):
    classes = []
    for c in CLASS.finditer(m):
        o = c.end() - 1
        classes.append((c.group(1), c.group(2), o, match(m, o, "{", "}")))
    funcs = []
    for mo in FUNC.finditer(m):
        f = Func()
        f.name = mo.group(2)
        f.lambda_ = False
        f.start = mo.start()
        header(t, m, f, mo.end() - 1, classes)
        funcs.append(f)
    for mo in LAMBDA.finditer(m):
        f = Func()
        f.lambda_ = True
        f.name = "lambda"
        f.start = mo.start()
        header(t, m, f, mo.end() - 1, classes)
        funcs.append(f)
    funcs.sort(key=lambda f: f.start)
    for i, f in enumerate(funcs):
        f.id = i
    return classes, funcs

def inner(funcs, pos):
    best = None
    for f in funcs:
        if f.bo < pos < f.bc and (best is None or f.bo > best.bo):
            best = f
    return best

def class_at(classes, pos):
    best = None
    for c in classes:
        if c[2] < pos < c[3] and (best is None or c[2] > best[2]):
            best = c
    return best

# ---------------------------------------------------------------- instrumentation
TRACE_FUNCS = '''
define function __join(names): {
   let seen = {}
   let out = []
   for n in names do: {
      if n is not in seen: { seen[n] = true
         out.append(n) }
   }
   if length(out) === 0: { return "?" }
   return out.join("|")
}
define function __d(v): {
   let t = typeof(v)
   if t === "integer": {
      if v > 9223372036854775807 or v < -9223372036854775807: { return "bigint" }
      return "int"
   }
   if t === "float": { return "float" }
   if t === "string": { return "str" }
   if t === "boolean": { return "bool" }
   if t === "None": { return "None" }
   if t === "list" or t === "set": {
      let parts = []
      let i = 0
      for e in v do: {
         if i < 8: { parts.append(__d(e)) }
         i = i + 1
      }
      return t + "[" + __join(parts) + "]"
   }
   if t === "tuple": {
      let parts = []
      for e in v do: { parts.append(__d(e)) }
      return "tuple[" + parts.join(",") + "]"
   }
   if t === "dictionary": {
      let ks = []
      let vs = []
      let i = 0
      for k, e in v do: {
         if i < 8: { ks.append(__d(k))
            vs.append(__d(e)) }
         i = i + 1
      }
      return "dict[" + __join(ks) + "," + __join(vs) + "]"
   }
   if t === "instance": { return v.__class_name__ }
   if t === "class": { return "class[" + v.__class_name__ + "]" }
   return t
}
define function __tr(key, v): {
   println("\\x01T|" + key + "|" + __d(v))
   return v
}
'''
TRACE_FUNCS = TRACE_FUNCS.replace("\\x01", "\x01")

class Site:
    pass

def scope_of(f, classes, pos, name):
    if name.startswith("self."):
        c = class_at(classes, pos)
        return "C" + (c[0] if c else "?")
    return str(f.id)

def instrument(t):
    """returns (traced text, structure) ; structure has the sites for the rewrite"""
    m = mask(t)
    classes, funcs = parse(t, m)
    edits = []          # (pos, end, text)
    sites = []          # let / field sites
    ret_nonempty = collections.defaultdict(int)
    for f in funcs:
        pre = ""
        for (s, e, kind, name, ty, dflt) in f.params:
            if name:
                v = name if kind in ("", "@", "$", None) else name
                pre += "\n__tr(\"d%d:p:%s\", %s)" % (f.id, name, v)
        if pre:
            edits.append((f.bo + 1, f.bo + 1, pre + "\n"))
    for mo in re.finditer(r"\breturn\b", m):
        f = inner(funcs, mo.start())
        if f is None:
            continue
        s = mo.end()
        e = trim(m, s, expr_end(m, s))
        if not m[s:e].strip():
            edits.append((mo.start(), mo.start(), "__tr(\"d%d:ret\", None)\n" % f.id))
        else:
            ret_nonempty[f.id] += 1
            f.returns.append(t[s:e].strip())
            f.ret_spans.append((s, e))
            edits.append((s, e, " __tr(\"d%d:ret\", (%s))" % (f.id, t[s:e].strip())))
    for mo in LET.finditer(m):
        f = inner(funcs, mo.start())
        name = mo.group(2)
        s = mo.end()
        e = trim(m, s, expr_end(m, s))
        if not t[s:e].strip():
            continue
        st = Site()
        st.id = len(sites)
        st.name, st.start, st.eq = name, mo.start(), (mo.end() - 1)
        st.fid = f.id if f else None
        st.lambda_ = False
        c = class_at(classes, mo.start())
        st.cls = c[0] if c else None
        st.mods = mo.group(1)
        st.tw = (s, e)
        st.scope = ("C" + (st.cls or "?")) if name.startswith("self.") else (str(f.id) if f else "G")
        sites.append(st)
        st.unpack = "," in name and len(split_top(m, s, e)) == 1  # S16: `let a, b = pair` stays untyped and unlocked (the VM refuses `:=` for one value)
        st.multi = "," in name or bool(re.search(r"\bfor\s*$", m[max(0, mo.start() - 8):mo.start()]))
        if st.multi or (st.lambda_ and f is not None):
            continue
        edits.append((s, e, " __tr(\"s%d\", (%s))" % (st.id, t[s:e].strip())))
    # appends, adds, d[k] = v  (element types of empty literals)
    for mo in re.finditer(r"\b(self\.\w+|\w+)\.(append|add)\(", m):
        po = mo.end() - 1
        pc = match(m, po, "(", ")")
        a, b = split_top(m, po + 1, pc)[0]
        f = inner(funcs, mo.start())
        if f is None or not t[a:b].strip():
            continue
        edits.append((a, b, "__tr(\"e:%s:%s\", (%s))" % (scope_of(f, classes, mo.start(), mo.group(1)), mo.group(1), t[a:b].strip())))
    for mo in re.finditer(r"(?m)^(\s*)(self\.\w+|\w+)\[", m):
        bo = mo.end() - 1
        bc = match(m, bo, "[", "]")
        if bc < 0:
            continue
        rest = m[bc + 1:bc + 6]
        mm = re.match(r"\s*=(?!=)", rest)
        f = inner(funcs, mo.start())
        if not mm or f is None:
            continue
        s = bc + 1 + mm.end()
        e = trim(m, s, expr_end(m, s))
        if not t[s:e].strip():
            continue
        sc = scope_of(f, classes, mo.start(), mo.group(2))
        edits.append((s, e, " __tr(\"v:%s:%s\", (%s))" % (sc, mo.group(2), t[s:e].strip())))
        edits.append((bo + 1, bc, "__tr(\"k:%s:%s\", (%s))" % (sc, mo.group(2), t[bo + 1:bc].strip())))
    for mo in re.finditer(r"(?m)(?:^|(?<=[{;]))[ \t]*([A-Za-z_]\w*(?:\.\w+)?)[ \t]*=(?![=>])", m):
        f = inner(funcs, mo.start())
        if f is None or mo.group(1) in ("let", "self"):
            continue
        if "." in mo.group(1) and not mo.group(1).startswith("self."):
            s = mo.end()
            e = trim(m, s, expr_end(m, s))
            if t[s:e].strip():
                edits.append((s, e, " __tr(\"af:%s\", (%s))" % (mo.group(1).split(".")[1], t[s:e].strip())))
            continue
        s = mo.end()
        e = trim(m, s, expr_end(m, s))
        if not t[s:e].strip():
            continue
        edits.append((s, e, " __tr(\"a:%s:%s\", (%s))" % (scope_of(f, classes, mo.start(), mo.group(1)), mo.group(1), t[s:e].strip())))
    text = TRACE_FUNCS + "\n" + apply(t, edits)
    return text, (m, classes, funcs, sites, ret_nonempty)

def apply(t, edits):
    # drop edits nested in another edit (keep the outer one is wrong for traces: keep both by processing inner first is complex)
    edits = sorted(edits, key=lambda x: (x[0], x[1]))
    res, last = [], 0
    for (s, e, r) in edits:
        if s < last:
            continue        # overlapping: skipped (the site stays untraced)
        res.append(t[last:s])
        res.append(r)
        last = e
    res.append(t[last:])
    return "".join(res)

# ---------------------------------------------------------------- type algebra
def split_args(s):
    out, d, cur = [], 0, ""
    for c in s:
        if c == "[":
            d += 1
        elif c == "]":
            d -= 1
        if c == "," and d == 0:
            out.append(cur)
            cur = ""
        else:
            cur += c
    out.append(cur)
    return out

def parse_ty(s):
    s = s.strip()
    if "|" in s and not s.startswith(("list[", "dict[", "set[", "tuple[")) or (("|" in s) and top_bar(s)):
        parts = [p for p in top_split(s, "|")]
        return ("union", [parse_ty(p) for p in parts])
    i = s.find("[")
    if i > 0 and s.endswith("]"):
        return (s[:i], [parse_ty(a) for a in split_args(s[i + 1:-1])])
    return (s, [])

def top_bar(s):
    d = 0
    for c in s:
        d += (c == "[") - (c == "]")
        if c == "|" and d == 0:
            return True
    return False

def top_split(s, sep):
    out, d, cur = [], 0, ""
    for c in s:
        d += (c == "[") - (c == "]")
        if c == sep and d == 0:
            out.append(cur)
            cur = ""
        else:
            cur += c
    out.append(cur)
    return out

def show(t):
    h, a = t
    if h == "union":
        return " | ".join(show(x) for x in a)
    return h + ("[" + ", ".join(show(x) for x in a) + "]" if a else "")

BAD = ("function", "range", "?", "instance", "dictionary", "tuple[]", "object")

class Unify:
    def __init__(self, parents):
        self.parents = parents          # class -> parent list

    def ancestors(self, c):
        out, work = [], [c]
        while work:
            x = work.pop(0)
            if x not in out:
                out.append(x)
                work.extend(self.parents.get(x, []))
        return out

    def two(self, a, b):
        if a == b:
            return a
        if {a[0], b[0]} == {"int", "bigint"}:
            return ("bigint", [])
        if a[0] == "?":
            return b
        if b[0] == "?":
            return a
        if a[0] == b[0] == "class" and a[1] and b[1]:       # class[Dog] and class[Cat]: class[Animal]
            u = self.two(a[1][0], b[1][0])
            return ("class", [u]) if u is not None else ("class", [])
        if a[0] == b[0] == "tuple" and not (len(a[1]) == len(b[1]) and ("...", []) not in a[1] + b[1]):
            # tuples of other lengths: tuple[T, ...] when all the elements share one type
            els = [x for x in a[1] + b[1] if x != ("...", []) and x != ("", [])]
            e = None
            for x in els:
                e = x if e is None else self.two(e, x)
                if e is None:
                    return None
            return ("tuple", [e, ("...", [])]) if e is not None else None
        if a[0] == b[0] and len(a[1]) == len(b[1]) and a[0] in ("list", "set", "dict", "tuple"):
            args = []
            for x, y in zip(a[1], b[1]):
                u = self.two(x, y)
                if u is None:
                    return None
                args.append(u)
            return (a[0], args)
        if a[0] in self.parents and b[0] in self.parents:      # two user classes: nearest common ancestor
            for x in self.ancestors(a[0]):
                if x in self.ancestors(b[0]):
                    return (x, [])
        return None

    def simp(self, t):
        """a union written by the tracer (`list[str] | list[?]`): merge the members that unify"""
        h, a = t
        if h == "union":
            ms = []
            for x in map(self.simp, a):
                for i, y in enumerate(ms):
                    u = self.two(y, x) if "None" not in (y[0], x[0]) else None
                    if u is not None:
                        ms[i] = u
                        break
                else:
                    ms.append(x)
            return ms[0] if len(ms) == 1 else ("union", ms)
        return (h, [self.simp(x) for x in a]) if a else t

    def many(self, tys):
        """one type from several observations or None"""
        tys = [self.simp(x) for x in tys]
        none = any(x == ("None", []) for x in tys)
        rest = [x for x in tys if x != ("None", [])]
        cur = None
        for x in rest:
            if cur is None:
                cur = x
            else:
                cur = self.two(cur, x)
                if cur is None:
                    return None
        if cur is None:
            return ("None", []) if none else None
        if self.hole(cur):
            return None
        if none:
            return ("union", [cur, ("None", [])])
        return cur

    def hole(self, t):
        h, a = t
        if h == "union":
            return any(self.hole(x) for x in a)
        if h in ("list", "set", "dict", "tuple"):
            return not a or any(self.hole(x) for x in a)
        if h == "class":
            return False
        return not (h in ("int", "float", "str", "bool", "bigint", "None", "...") or h in self.parents or h.endswith("Error"))

def class_parents(t, m):
    ps = {}
    for c in CLASS.finditer(m):
        ps[c.group(1)] = [x.strip() for x in c.group(2).split(",")] if c.group(2) else []
    return ps

# ---------------------------------------------------------------- run
def run(ymm, path, timeout=60, cwd=None):
    try:
        r = subprocess.run([ymm, path], cwd=cwd, capture_output=True, text=True, timeout=timeout, stdin=subprocess.DEVNULL, errors="replace")
        return r.stdout, r.stderr, r.returncode
    except subprocess.TimeoutExpired:
        return "", "timeout", 124

def norm(out):
    return re.sub(r"Program finished successfully in \S+ seconds with code -?\d+\n?", "", out)

def observe(ymm, text, workdir, src_dir):
    """run the traced copy; returns dict key -> set of type strings; and the output of the run"""
    p = os.path.join(workdir, "trace.ymm")
    open(p, "w", encoding="utf-8").write(text)
    out, err, rc = run(ymm, p, cwd=src_dir if src_dir else workdir)
    obs = collections.defaultdict(set)
    for line in out.split("\n"):
        if line.startswith(TRACE_MARK):
            k, _, v = line[len(TRACE_MARK):].partition("|")
            obs[k].add(v)
    return obs, rc

def literal_type(s):
    s = s.strip()
    if re.fullmatch(r"-?\d+", s):
        return "int" if abs(int(s)) < 2**63 else "bigint"
    if re.fullmatch(r"-?\d+\.\d*(e-?\d+)?", s):
        return "float"
    if s in ("true", "false"):
        return "bool"
    if s == "None":
        return "None"
    if re.fullmatch(r'f?"[^"]*"', s):
        return "str"
    return None

_base_cache = {}

def probe_run(text, ymm, src_dir):
    cp = os.path.join(src_dir, "__probe_tmp.ymm")
    try:
        open(cp, "w", encoding="utf-8").write(text)
        o = run(ymm, cp, timeout=20, cwd=src_dir)
    finally:
        if os.path.exists(cp):
            os.remove(cp)
    return (norm(o[0]), o[2]) if o[2] != 124 else None

def probe_base(t, ymm, src_dir):
    k = hash(t)
    if k not in _base_cache:
        _base_cache[k] = probe_run(t, ymm, src_dir)
    return _base_cache[k]

def convert(ymm, t, src_dir=None, importers=None):
    """returns the strict text and a note"""
    t = t.replace("\r\n", "\n")
    traced, (m, classes, funcs, sites, retn) = instrument(t)
    with tempfile.TemporaryDirectory(dir=os.environ.get("TMPDIR")) as d:
        obs, rc = observe(ymm, traced, d, src_dir)
        # a module is never run on its own: run the programs that import it, with the traced copy laid over it (S14)
        for root, imp_rel, mod_rel in (importers or []):
            mp = os.path.join(root, mod_rel)
            try:
                bak = open(mp, "rb").read()
            except OSError:
                continue
            try:
                open(mp, "w", encoding="utf-8").write(traced)
                o_, _, _ = run(ymm, os.path.basename(imp_rel), cwd=os.path.dirname(os.path.join(root, imp_rel)) or root)
            finally:
                open(mp, "wb").write(bak)
            for line in o_.split("\n"):
                if line.startswith(TRACE_MARK):
                    k_, _, v_ = line[len(TRACE_MARK):].partition("|")
                    obs[k_].add(v_)
        if os.environ.get("TS_DEBUG") and not obs:
            print("no trace:", src_dir, rc, file=sys.stderr)
    uni = Unify(class_parents(t, m))

    def ty_of(key):
        if key not in obs:
            return None
        r = uni.many([parse_ty(x) for x in obs[key]])
        return r

    def num_union(key):
        """several types seen at one parameter / return and no common one: their union (`int | float`: a `float` slot would turn 7 into 7.0).
        Only plain types (no function, no unknown element type), at most 4 members."""
        o = obs.get(key)
        if not o or len(o) > 6:
            return None
        ms = []
        for x in o:
            for part in top_split(x, "|") if top_bar(x) else [x]:
                ms.append(parse_ty(part))
        u = uni.simp(("union", ms))
        mem = u[1] if u[0] == "union" else [u]
        if u[0] != "union" or len(mem) > 4 or any(h in BAD or h == "" for h in re.findall(r"[\w?]+", show(u))):
            return None
        return ("union", sorted(mem, key=lambda t_: (t_[0] == "None", t_[0] != "int", show(t_))))

    def side(kind, scope, name):
        if scope == "G":
            ks = [k for k in obs if k.startswith(kind + ":") and k.endswith(":" + name)]
            return uni.many([parse_ty(x) for k in ks for x in obs[k]]) if ks else None
        return ty_of("%s:%s:%s" % (kind, scope, name))

    def elem_fix(site_key_scope, name, ty):
        """fill list[?] / set[?] / dict[?,?] from the append / add / d[k] = v observations"""
        if ty is None:
            return None
        h, a = ty
        if h in ("list", "set") and a == [("?", [])]:
            e = side("e", site_key_scope, name)
            return (h, [e]) if e else None
        if h == "dict" and a == [("?", []), ("?", [])]:
            k, v = side("k", site_key_scope, name), side("v", site_key_scope, name)
            return ("dict", [k, v]) if k and v else None
        return ty

    base = []

    def probe(st, u):
        """an empty collection nothing was seen put into: let the VM's typed collections choose the element type"""
        if not src_dir:
            return None
        atoms = ["int", "str", "float", "bool", "bigint"]
        seen = set()
        for v in obs.values():
            seen |= {x for x in v if "?" not in x and x not in ("None", "function", "instance")}
        classes_ = [c for c in uni.parents]
        cands = atoms + sorted(x for x in seen if x not in atoms and "|" not in x)[:6] + classes_[:4]
        h = u[0]
        if h in ("list", "set"):
            trials = [(h, [parse_ty(c)]) for c in cands]
        else:
            trials = [("dict", [parse_ty(k), parse_ty(v)]) for k in cands[:4] for v in cands[:8]]
        want = probe_base(t, ymm, src_dir)
        if want is None:
            return None
        for tr in trials[:30]:
            variant = t[:st.eq] + ": %s =" % show(tr) + t[st.eq + 1:]
            got = probe_run(variant, ymm, src_dir)
            if got == want:
                return tr
        return None

    edits = []
    pending_fn = []
    # lets and fields
    for st in sites:
        if st.lambda_:
            continue
        if st.multi:
            if getattr(st, "unpack", False):
                continue
            edits.append((st.eq, st.eq + 1, ":="))
            continue
        ty = None
        raw = obs.get("s%d" % st.id)
        if raw is not None:
            alls = [parse_ty(x) for x in raw]
            if True:     # S14: every assignment too (`let r = 0` then bigint values: bigint)
                if st.scope == "G":
                    ks = [k for k in obs if k.startswith("a:") and k.endswith(":" + st.name)]
                else:
                    ks = ["a:%s:%s" % (st.scope, st.name)]
                if st.name.startswith("self."):
                    ks.append("af:" + st.name[5:])
                alls += [parse_ty(x) for k in ks for x in obs.get(k, ())]
            ty = uni.many(alls)
            if ty is None:
                u = None
                for x in alls:
                    u = x if u is None else (uni.two(u, x) if u else None)
                if u is not None and u[0] in ("list", "set", "dict"):
                    ty = elem_fix(st.scope, st.name, u)
                    if ty is None:
                        ty = probe(st, u)
        if ty is not None and ty[0] == "None":
            ty = None
        if ty is not None and re.search(r"\bclass\b.*\bfunction\b", show(ty)):
            ty = None       # a module namespace (`let g = geometry`) has a dict-like value type: let the checker infer the namespace
        if ty is None and raw == {"function"}:
            pending_fn.append(st)
            continue
        if ty is not None:
            # replace `let NAME =` with `let NAME: T =`
            edits.append((st.eq, st.eq + 1, ": %s =" % show(ty)))
        else:
            # inferred declaration when the value is readable by the checker
            if os.environ.get("TS_DEBUG") and raw is not None:
                print("  unresolved let %s obs=%s" % (st.name, sorted(raw)), file=sys.stderr)
            edits.append((st.eq, st.eq + 1, ":="))
    # functions: parameter and return types, a few rounds because a function type needs the types of the function it names
    PT, RT = {}, {}
    top = {f.name: f for f in funcs if not f.lambda_ and f.cls is None}
    for f in funcs:
        for (s_, e_, kind, name, ty, dflt) in f.params:
            if name and ty and not re.fullmatch(r"(list|dict|set|tuple|function)(\(\))?", ty.strip()):
                PT[(f.id, name)] = ty.strip()
        if f.hasret and f.ret and not re.fullmatch(r"(list|dict|set|tuple|function)(\(\))?", f.ret.strip()):
            RT[f.id] = f.ret.strip()

    def sig(g):
        ps = []
        for (s_, e_, kind, name, ty, dflt) in g.params:
            if name is None or kind in ("*", "**", "@") or (g.id, name) not in PT:
                return None
            ps.append(PT[(g.id, name)])
        if g.id not in RT:
            return None
        return "function[(%s) -> %s]" % (", ".join(ps), RT[g.id])

    def sig_of_span(a_, b_):
        txt = m[a_:b_].strip()
        if txt.startswith("define"):
            ls = [lf for lf in funcs if lf.lambda_ and a_ <= lf.start < b_]
            return sig(min(ls, key=lambda x: x.start)) if ls else None
        if re.fullmatch(r"\w+", txt) and txt in top:
            return sig(top[txt])
        return None

    callsites = {}
    for mo in re.finditer(r"\b(\w+)\s*\(", m):
        g = top.get(mo.group(1))
        if g is None or m[max(0, mo.start() - 9):mo.start()].rstrip().endswith("function"):
            continue
        po = mo.end() - 1
        pc = match(m, po, "(", ")")
        if pc > 0:
            callsites.setdefault(g.id, []).append(split_top(m, po + 1, pc))

    def fn_from_callers(g, idx):
        sigs = set()
        for args in callsites.get(g.id, []):
            if idx >= len(args):
                continue
            a_, b_ = args[idx]
            if "=" in m[a_:b_] and re.match(r"\s*\w+\s*=(?!=)", m[a_:b_]):
                return None
            sg = sig_of_span(a_, b_)
            if sg is None:
                return None
            sigs.add(sg)
        return sigs.pop() if len(sigs) == 1 else None

    for rnd in range(3):
        for f in funcs:
            if f.hasret and f.ret and not re.fullmatch(r"(list|dict|set|tuple|function)(\(\))?", f.ret.strip()):
                continue
            r = ty_of("d%d:ret" % f.id) or num_union("d%d:ret" % f.id)
            has_value = retn.get(f.id, 0) > 0
            rs = None
            if f.name == "__construct__":
                rs = "object"
            elif f.name == "__destruct__" or not has_value:
                rs = "None"
            elif r is not None:
                rs = show(r)
            elif obs.get("d%d:ret" % f.id) == {"function"}:
                sg = {sig_of_span(a_, b_) for (a_, b_) in f.ret_spans}
                rs = sg.pop() if len(sg) == 1 and None not in sg else None
            else:
                lts = {literal_type(x) for x in f.returns}
                rs = lts.pop() if len(lts) == 1 and None not in lts else None
            if rs == "bigint" and "===" in t:
                rs = None  # S16 F1: the VM does not keep `f(x) === 15` true for a result typed bigint
            if rs:
                RT[f.id] = rs
        for f in funcs:
            for idx, (s_, e_, kind, name, ty, dflt) in enumerate(f.params):
                bare = bool(ty) and re.fullmatch(r"(list|dict|set|tuple|function)(\(\))?", ty.strip())
                if name is None or (ty and not bare):
                    continue
                r = ty_of("d%d:p:%s" % (f.id, name)) or (num_union("d%d:p:%s" % (f.id, name)) if kind not in ("*", "**") else None)
                rs = None
                if obs.get("d%d:p:%s" % (f.id, name)) == {"function"}:
                    rs = fn_from_callers(f, idx)
                elif r is None and dflt:
                    lt = literal_type(dflt)
                    r = parse_ty(lt) if lt else None
                if r is None and kind in ("*", "**") and obs.get("d%d:p:%s" % (f.id, name)):
                    # the extra arguments had several types: one union of the element / value types
                    els = []
                    for x in obs["d%d:p:%s" % (f.id, name)]:
                        t_ = parse_ty(x)
                        if kind == "*" and t_[0] == "tuple":
                            els += [e for e in t_[1] if e[0] not in ("...", "", "?")]
                        elif kind == "**" and t_[0] == "dict" and len(t_[1]) == 2 and t_[1][1][0] not in ("?", ""):
                            els.append(t_[1][1])
                    if els:
                        u = uni.simp(("union", els)) if len(els) > 1 else els[0]
                        if not any(h in BAD for h in re.findall(r"[\w?]+", show(u))):
                            rs = show(u)
                elif r is not None:
                    if kind == "*":
                        if r[0] in ("list", "tuple") and r[1]:
                            r = uni.many(list(r[1])) if r[0] == "tuple" else r[1][0]
                    elif kind == "**":
                        r = r[1][1] if r[0] == "dict" and len(r[1]) == 2 else r
                    rs = show(r) if r else None
                if rs:
                    PT[(f.id, name)] = rs
    # edits
    hints = {}
    for f in funcs:
        if not f.hasret and f.id in RT:
            edits.append((f.pc + 1, f.pc + 1, " -> " + RT[f.id]))
        elif f.hasret and f.ret and re.fullmatch(r"(list|dict|set|tuple|function)(\(\))?", f.ret.strip()) and f.id in RT:
            mo = re.search(r"->\s*(list|dict|set|tuple|function)(\(\))?", m[f.pc:f.bo])
            edits.append((f.pc + mo.start() + 2, f.pc + mo.end(), " " + RT[f.id]))
        elif not f.hasret:
            hints[(f.name, "->")] = sorted(obs.get("d%d:ret" % f.id, []))
            if os.environ.get("TS_DEBUG"):
              print("  unresolved return d%d %s obs=%s" % (f.id, f.name, sorted(obs.get("d%d:ret" % f.id, []))), file=sys.stderr)
        for (s_, e_, kind, name, ty, dflt) in f.params:
            bare = bool(ty) and re.fullmatch(r"(list|dict|set|tuple|function)(\(\))?", ty.strip())
            if name is None or (ty and not bare):
                continue
            if (f.id, name) not in PT:
                hints[(f.name, name)] = sorted(obs.get("d%d:p:%s" % (f.id, name), []))
                if os.environ.get("TS_DEBUG"):
                    print("  unresolved param d%d %s.%s obs=%s" % (f.id, f.name, name, sorted(obs.get("d%d:p:%s" % (f.id, name), []))), file=sys.stderr)
                continue
            ps = t[s_:e_]
            if bare:
                mo = re.search(r":\s*" + re.escape(ty.strip()), ps)
                edits.append((s_ + mo.start(), s_ + mo.end(), ": " + PT[(f.id, name)]))
                continue
            mo = re.search(r"\b%s\b" % re.escape(name), ps)
            at = s_ + mo.end()
            edits.append((at, at, ": " + PT[(f.id, name)]))
    for st in pending_fn:
        sg = sig_of_span(*st.tw)
        edits.append((st.eq, st.eq + 1, (": %s =" % sg) if sg else ":="))
    text = apply(t, edits)
    lines = text.split("\n")
    at = 1 if lines and lines[0].startswith("#!") else 0
    if at == 0 and lines and (not lines[0].strip() or lines[0].lstrip().startswith("~")):
        lines[0] = "#mode=strict"       # S14: a blank or `~` first line is replaced, so that line numbers stay the same
    elif at == 0 and lines:
        lines[0] = "#mode=strict " + lines[0]       # code on line 1: the pragma goes in front of it on the same line (line numbers stay)
    else:
        lines.insert(at, "#mode=strict")
    text = "\n".join(lines)
    LAST_HINTS[threading.get_ident()] = hints
    if src_dir and not os.environ.get("TS_NOREPAIR"):
        text = repair(ymm, text, src_dir, t, hints)
    return text

# ---------------------------------------------------------------- S14: repair loop driven by the checker
ERR = re.compile(r"^error\[(S\d+) ([\w-]+)\]: (.*)\n\s*--> \S+?:(\d+):(\d+)", re.M)
BASIC = ["int", "str", "float", "bool", "list[int]", "list[str]", "list[float]", "dict[str, int]", "dict[str, str]", "bigint"]

def check_text(ymm, text, d):
    p = os.path.join(d, "__repair_tmp.ymm")
    try:
        open(p, "w", encoding="utf-8").write(text)
        try:
            r = subprocess.run([ymm, "-c", "__repair_tmp.ymm"], cwd=d, capture_output=True, text=True, timeout=30, errors="replace", stdin=subprocess.DEVNULL)
        except subprocess.TimeoutExpired:
            return [], 99999
    finally:
        for x in (p, p[:-4] + ".ymc"):
            if os.path.exists(x):
                os.remove(x)
    errs = [(c, k, msg, int(l), int(col)) for c, k, msg, l, col in ERR.findall(r.stderr)]
    mo = re.search(r"\((\d+) errors?(?:, \d+ warnings?)?\)", r.stderr)
    return errs, (int(mo.group(1)) if mo else (0 if r.returncode == 0 else 99999))

def offset(text, line, col):
    i = 0
    for _ in range(line - 1):
        i = text.index("\n", i) + 1
    return i + col - 1

def unpragma(text, orig):
    """the program without its pragma, with the line numbers of the original"""
    lines = text.split("\n")
    mp = re.match(r"#mode\s*=\s*strict[ \t]+(?=\S)", lines[0])
    if mp: # the pragma shares line 1 with code: drop only the pragma
        lines[0] = lines[0][mp.end():]
    elif len(lines) == len(orig.replace("\r\n", "\n").split("\n")):
        lines[0] = ""
    else:
        del lines[0]
    return "\n".join(lines)

def hint_types(hints, fname, pname):
    """what the traced run saw at that place: each type, and the union of several"""
    seen = [x for x in (hints or {}).get((fname, pname), []) if "?" not in x and x not in ("function", "instance")]
    out = list(seen)
    if len(seen) > 1:
        out.append(" | ".join(seen))
    return out

def from_calls(text, at, msg):
    """candidate types of a parameter: the declared types of the variables the calls pass at that position (`f(1, @memo)` with `let memo: dict[int, bigint]`)"""
    mo = re.search(r"of '(\w+)'", msg)
    if not mo or mo.group(1) == "lambda":
        return []
    m = mask(text)
    d, i = 0, at
    while i > 0:                       # back to the "(" of the header
        i -= 1
        if m[i] == ")":
            d += 1
        elif m[i] == "(":
            if d == 0:
                break
            d -= 1
    dd, idx = 0, 0
    for ch in m[i + 1:at]:
        dd += ch in "([{"
        dd -= ch in ")]}"
        idx += ch == "," and dd == 0
    out = []
    for c in re.finditer(r"\b%s\s*\(" % re.escape(mo.group(1)), m):
        po = c.end() - 1
        if m[max(0, c.start() - 9):c.start()].rstrip().endswith("function") or po == i:
            continue
        pc = match(m, po, "(", ")")
        args = split_top(m, po + 1, pc) if pc > 0 else []
        if idx < len(args):
            a_, b_ = args[idx]
            nm = text[a_:b_].strip().lstrip("@$").strip()
            if re.fullmatch(r"\w+", nm):
                for dm in re.finditer(r"\blet\s+(?:const\s+)?%s\s*:\s*([^=\n]+?)\s*=" % re.escape(nm), text):
                    out.append(dm.group(1).strip())
    return list(dict.fromkeys(out))

def static_returns(text, at):
    """candidate result types of the function whose header is at `at`, read from its `return` expressions (a function the traced run never reached)"""
    m = mask(text)
    po = m.find("(", at)
    pc = match(m, po, "(", ")") if po >= 0 else -1
    bo = m.find("{", pc) if pc > 0 else -1
    bc = match(m, bo, "{", "}") if bo > 0 else -1
    if bc < 0:
        return []
    body, mb = text[bo + 1:bc], m[bo + 1:bc]
    seen, unknown = [], False
    for r in re.finditer(r"\breturn\b([^\n;}]*)", mb):
        ex = body[r.start(1):r.end(1)].strip()
        if not ex:
            t = "None"
        else:
            t = literal_type(ex)
            if t is None:
                if ex.startswith("not ") or re.search(r"===|!==|<=|>=|\bis\b", ex):
                    t = "bool"
                elif ex.startswith(('"', 'f"', "'")):
                    t = "str"
                elif re.fullmatch(r"[\d\s+\-*%()]+", ex) or re.fullmatch(r"(length|len)\(.*\)", ex):
                    t = "int"
        if t is None:
            unknown = True
        elif t not in seen:
            seen.append(t)
    out = []
    if seen and not unknown:
        out.append(" | ".join(sorted(seen, key=lambda x: x == "None")))
    return out

def repair(ymm, text, d, orig, hints=None, rounds=80):
    """A missing parameter / return type that the traced run could not give (function never called, never returned, a lambda that was never
    called): try the candidate types at that place and keep the one after which the checker has fewer errors. Generic: no knowledge of the program."""
    classes = re.findall(r"^\s*define\s+class\s+(\w+)", text, re.M)[:6]
    cands = BASIC + classes
    want = probe_base(orig, ymm, d)

    def same_out(t2):
        """the annotated program run WITHOUT the pragma (the VM then checks the annotations as it runs) prints what the original printed"""
        return want is not None and probe_run(unpragma(t2, orig), ymm, d) == want

    for _ in range(rounds):
        errs, n = check_text(ymm, text, d)
        tgt = None
        widen = None
        if True:
            for e in errs:
                mo = re.fullmatch(r"cannot assign to '([\w.]+)': found (.+), expected (.+)", e[2])
                if e[0] == "S0017" and mo:
                    d_ = list(re.finditer(r"\blet\s+(?:const\s+)?%s\s*:\s*%s\s*=" % (re.escape(mo.group(1)), re.escape(mo.group(3))), text))
                    if d_:
                        widen, tgt = (d_[-1], mo.group(2), mo.group(3)), e
                        break
        if tgt is None:
            # `let x: tuple[int, int, int] = tuple(xs)`: the value is a tuple[int, ...] (its length is not static): declare that
            for e in errs:
                mo = re.fullmatch(r"cannot (?:initialise|assign to) '([\w.]+)': found (tuple\[.*, \.\.\.\]|[\w\[\]]+(?: \| [\w\[\]]+)+), expected (tuple\[.*\]|[\w\[\]]+)", e[2])
                if e[0] == "S0017" and mo:
                    d_ = list(re.finditer(r"\blet\s+(?:const\s+)?%s\s*:\s*%s\s*=" % (re.escape(mo.group(1)), re.escape(mo.group(3))), text))
                    if d_:
                        a_ = d_[-1].start() + d_[-1].group(0).index(":")
                        t2 = text[:a_] + ": %s =" % mo.group(2) + text[d_[-1].end():]
                        e2, n2 = check_text(ymm, t2, d)
                        if n2 < n and same_out(t2):
                            text, tgt = t2, "done"
                            break
            if tgt == "done":
                continue
        if tgt is None:
            # `-> Circle` seen from one call, but the body returns the parent class (`return obj()`): declare what the body returns
            for e in errs:
                mo = re.fullmatch(r"cannot return from '(\w+)': found ([^|]+), expected ([^|]+)", e[2])
                if e[0] == "S0017" and mo and mo.group(2) != mo.group(3):
                    m_ = mask(text)
                    for fm in re.finditer(r"\bfunction\s+%s\s*\(" % re.escape(mo.group(1)), m_):
                        pc = match(m_, fm.end() - 1, "(", ")")
                        ar = re.compile(r"\s*->\s*%s\s*:" % re.escape(mo.group(3))).match(text, pc + 1) if pc > 0 else None
                        if ar:
                            a_ = ar.group(0).index(mo.group(3), ar.group(0).index("->")) + pc + 1
                            t2 = text[:a_] + mo.group(2) + text[a_ + len(mo.group(3)):]
                            e2, n2 = check_text(ymm, t2, d)
                            if n2 < n and same_out(t2):
                                text, tgt = t2, "done"
                            break
                    if tgt == "done":
                        break
            if tgt == "done":
                continue
        if tgt is None:
            if not any(e[0] == "S0023" and "would have the type None" in e[2] for e in errs): # a `:= None` locks the type: fix it first, the VM run without the pragma needs it
                tgt = next((e for e in errs if e[0] == "S0004"), None) or next((e for e in errs if e[0] == "S0005"), None)
        if tgt is None:
            # an empty `[]` / `{}` stored with `:=`: the type goes where it is stored; try the element types
            for e in errs:
                if e[0] == "S0023" and "would have the type None" in e[2]:
                    # `let v := None` that later holds a value: the traced run saw only the None; try `T | None`
                    try:
                        at = offset(text, e[3], e[4])
                    except ValueError:
                        break
                    ls = text.rfind("\n", 0, at) + 1
                    k = text.find(":=", at, text.find("\n", at) if text.find("\n", at) > 0 else len(text))
                    if k < 0:
                        continue
                    best = None
                    for T in ["int", "float", "str", "bool", "list[int]", "list[str]", "list[float]", "bigint"] + classes:
                        t2 = text[:k] + ": %s | None =" % T + text[k + 2:]
                        e2, n2 = check_text(ymm, t2, d)
                        if n2 < n and (best is None or n2 < best[0]) and same_out(t2):
                            best = (n2, t2)
                    if best:
                        text, tgt = best[1], "done"
                        break
            if tgt == "done":
                continue
            for e in errs:
                if e[0] == "S0023" and ("`[]`" in e[2] or "`{}`" in e[2] or "creates an empty" in e[2]):
                    try:
                        at = offset(text, e[3], e[4])
                    except ValueError:
                        break
                    ls = text.rfind("\n", 0, at) + 1
                    k = text.rfind(":=", ls, at)
                    if k < 0:
                        continue
                    if "`{}`" in e[2] or "empty dict" in e[2]:
                        ts = ["dict[%s, %s]" % (a_, b_) for a_ in ("str", "int") for b_ in ("int", "str", "float", "bool", "list[int]", "list[str]", "list[float]")]
                    else:
                        ts = ["list[%s]" % x for x in BASIC + classes]
                    best = None
                    for T in ts:
                        t2 = text[:k] + ": %s =" % T + text[k + 2:]
                        e2, n2 = check_text(ymm, t2, d)
                        if n2 < n and (best is None or n2 < best[0]) and same_out(t2):
                            best = (n2, t2)
                    if best:
                        text, tgt = best[1], "done"
                        break
            if tgt == "done":
                continue
        if tgt is None:
            # `let r = find(...)` whose value is `int | None` (a function that returns a value on one path and None on another):
            # the checker will not infer a union, so the declaration gets the type the checker names
            for e in errs:
                mo = re.fullmatch(r"the type of '(\w+)' cannot be inferred: the value is (.+)", e[2])
                if e[0] == "S0023" and mo:
                    try:
                        at = offset(text, e[3], e[4])
                    except ValueError:
                        break
                    ls = text.rfind("\n", 0, at) + 1
                    dm = re.compile(r"\blet\s+(const\s+)?%s\s*(:=|=)" % re.escape(mo.group(1))).search(text, ls, text.find("\n", at) if text.find("\n", at) > 0 else len(text))
                    if dm:
                        t2 = text[:dm.start()] + "let %s%s: %s =" % (dm.group(1) or "", mo.group(1), mo.group(2)) + text[dm.end():]
                        e2, n2 = check_text(ymm, t2, d)
                        if n2 < n and same_out(t2):
                            text, tgt = t2, "done"
                            break
            if tgt == "done":
                continue
        if tgt is None or n >= 99999:
            break
        c, k, msg, line, col = tgt
        if widen:
            # a variable that got a value of a wider class than the one seen first (`saved = e` with e caught as Error): widen the declared type
            dm, F, E = widen
            T = F + " | None" if E.endswith("| None") and "None" not in F else F
            st = text.index(E, dm.start() + dm.group(0).index(":")) 
            t2 = text[:st] + T + text[st + len(E):]
            e2, n2 = check_text(ymm, t2, d)
            if n2 < n and same_out(t2):
                text = t2
                continue
            break
        try:
            at = offset(text, line, col)
        except ValueError:
            break
        if c == "S0005":
            m = mask(text)
            po = m.find("(", at)
            pc = match(m, po, "(", ")") if po >= 0 else -1
            if pc < 0:
                break
            ins_at, mk = pc + 1, (lambda T: " -> " + T)
            fn = re.match(r"'(\w+)'", msg)
            cs = hint_types(hints, fn.group(1) if fn else "", "->") + static_returns(text, at) + cands + ["None"]
        else:
            mo = re.search(r"parameter '(.+?)' of", msg)
            if not mo or not text.startswith(mo.group(1).lstrip("*@"), at):
                break
            ins_at, mk = at + len(mo.group(1).lstrip("*@")), (lambda T: ": " + T)
            fn = re.search(r"of '(\w+)'", msg)
            pn = mo.group(1).lstrip("*@")
            cs = hint_types(hints, fn.group(1) if fn else "", pn) + from_calls(text, at, msg) + (["list[str]"] if fn and fn.group(1) == "main" else []) + cands
        same = sum(1 for e in errs if e[:3] == tgt[:3])
        best = fallback = None
        for T in cs:
            t2 = text[:ins_at] + mk(T) + text[ins_at:]
            e2, n2 = check_text(ymm, t2, d)
            if sum(1 for e in e2 if e[:3] == tgt[:3]) >= same:
                continue
            if fallback is None or n2 < fallback[0]:
                fallback = (n2, t2)
            if (best is None or n2 < best[0]) and same_out(t2):
                best = (n2, t2)
                if n2 == 0:
                    break
        best = best or (fallback if want is None else None)
        if best is None:
            break
        text = best[1]
    return runtime_widen(ymm, text, d, want, orig)

def runtime_widen(ymm, text, d, want, orig):
    """The annotated program, run without the pragma, stops with `Type mismatch for 'k': expected int(), got float()` where the original ran on
    (a name that starts as an int and later gets a float / a BigInt: `k **= -1`, `big *= 4`): give that declaration the type of the new value."""
    if want is None or want[1] != 0 and False:
        return text
    for _ in range(12):
        t2 = unpragma(text, orig)
        cp = os.path.join(d, "__probe_tmp.ymm")
        try:
            open(cp, "w", encoding="utf-8").write(t2)
            o = run(ymm, cp, timeout=20, cwd=d)
        finally:
            if os.path.exists(cp):
                os.remove(cp)
        if (norm(o[0]), o[2]) == want:
            break
        mo = re.search(r"Type mismatch for '(\w+)': expected (int|float)\(\), got (float|bigint)\(\)", o[1])
        if not mo or want[1] != 0:
            break
        name, old_t, new_t = mo.groups()
        if (old_t, new_t) not in (("int", "float"), ("int", "bigint")):
            break
        dm = list(re.finditer(r"\blet\s+(?:const\s+)?%s\s*:\s*%s\s*=" % (re.escape(name), old_t), text))
        if not dm:
            break
        a_ = dm[0].start() + dm[0].group(0).index(":")
        text = text[:a_] + ": %s =" % new_t + text[dm[0].end():]
    return text

# ---------------------------------------------------------------- driver
def files(paths):
    for p in paths:
        if os.path.isdir(p):
            for name in sorted(os.listdir(p)):
                if name.endswith(".ymm"):
                    yield os.path.join(p, name)
        else:
            yield p

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("paths", nargs="+")
    ap.add_argument("--ymm", default=os.path.join(HERE, "..", "build", "release", "ymm"))
    ap.add_argument("--check", action="store_true")
    ap.add_argument("--keep", help="with --check: folder to keep the converted programs that pass in")
    ap.add_argument("-o")
    a = ap.parse_args()
    ymm = os.path.abspath(a.ymm)
    if not a.check:
        src = open(a.paths[0], encoding="utf-8").read()
        res = convert(ymm, src, os.path.dirname(os.path.abspath(a.paths[0])))
        (open(a.o, "w", encoding="utf-8") if a.o else sys.stdout).write(res)
        return
    stats = collections.Counter()
    kinds, first = collections.Counter(), collections.Counter()
    rows = []
    with tempfile.TemporaryDirectory(dir=os.environ.get("TMPDIR")) as d:
        for f in files(a.paths):
            try:
                src = open(f, encoding="utf-8").read()
            except UnicodeDecodeError:
                continue
            if re.search(r"^\s*#mode\s*=", src, re.M):
                continue
            stats["total"] += 1
            sdir = os.path.dirname(os.path.abspath(f))
            try:
                conv = convert(ymm, src, sdir)
            except Exception as ex:      # converter bug: counts as failed
                stats["converter crash"] += 1
                rows.append((f, "crash", str(ex)))
                continue
            tmp = os.path.join(d, "t.ymm")
            open(tmp, "w", encoding="utf-8").write(conv)
            r = subprocess.run([ymm, "-c", "t.ymm"], cwd=d, capture_output=True, text=True, timeout=60, errors="replace")
            errs = re.findall(r"^error\[(S\d+ [\w-]+)\]", r.stderr, re.M)
            for e in errs:
                kinds[e] += 1
            if errs:
                first[errs[0]] += 1
            if r.returncode != 0:
                if not errs:
                    first["(other: syntax or compile)"] += 1
                mm = re.search(r"^(error.*)\n\s*--> (\S+)", r.stderr, re.M)
                rows.append((f, "check", (mm.group(1) + " @" + mm.group(2)) if mm else r.stderr.strip().split("\n")[0]))
                if os.environ.get("TS_KEEPFAIL"):
                    os.makedirs(os.environ["TS_KEEPFAIL"], exist_ok=True)
                    open(os.path.join(os.environ["TS_KEEPFAIL"], os.path.basename(f)), "w", encoding="utf-8").write(conv)
                continue
            stats["pass checker"] += 1
            # same output on the VM, run from the source's folder (imports, files)
            cp = os.path.join(sdir, "__conv_tmp.ymm")
            try:
                open(cp, "w", encoding="utf-8").write(conv)
                o1 = run(ymm, os.path.abspath(f), cwd=sdir)
                o2 = run(ymm, cp, cwd=sdir)
            finally:
                if os.path.exists(cp):
                    os.remove(cp)
            same = norm(o1[0]) == norm(o2[0]) and o1[2] == o2[2]
            if same:
                stats["same output on the VM"] += 1
                rows.append((f, "same", ""))
                if a.keep:
                    os.makedirs(a.keep, exist_ok=True)
                    nm = "h12_" + os.path.basename(f)
                    while os.path.exists(os.path.join(a.keep, nm)):
                        nm = nm[:-4] + "_b.ymm"
                    open(os.path.join(a.keep, nm), "w", encoding="utf-8").write(conv)
            else:
                rows.append((f, "differs", ""))
    for k in ("total", "pass checker", "same output on the VM", "converter crash"):
        print(f"{stats[k]:5d}  {k}")
    print("checker errors by kind (all errors, all failing files):")
    for k, n in kinds.most_common():
        print(f"  {n:6d}  {k}")
    print("first error of each failing file:")
    for k, n in first.most_common():
        print(f"  {n:6d}  {k}")
    if os.environ.get("TS_ROWS"):
        for r in rows:
            print(*r)

if __name__ == "__main__":
    main()
