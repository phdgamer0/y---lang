#!/usr/bin/env python3
"""Make the strict versions of the example programs (stage S14): convert with to_strict.py, verify, update strict_examples/MANIFEST.tsv.

usage: scripts/strict_examples_run.py [-j N] [--set A|B|all] [--only SUBSTRING] [--hand]
  A program whose strict version is hand edited is listed in strict_examples/HAND.txt (one manifest path per line): it is NEVER converted again,
  only re-verified (with --hand). Programs whose status is decided by hand are in strict_examples/OVERRIDES.tsv (path, status, reason): they are not
  converted either. A conversion that does not pass is kept in build/s14_fail/ (not in strict_examples/) for hand work.
The manifest is rewritten after every wave (modules first, then the programs that import them).
"""
import argparse, collections, concurrent.futures as cf, os, re, shutil, sys, tempfile, threading

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import strict_examples_check as C
import to_strict as T

FAIL = os.path.join(C.REPO, "build", "s14_fail")

def listing(which):
    out = []
    if which in ("A", "all"):
        for root, _, names in os.walk(C.SRC_A):
            for n in names:
                if n.endswith(".ymm"):
                    out.append(os.path.relpath(os.path.join(root, n), C.REPO))
    if which in ("B", "all"):
        for ch in sorted(os.listdir(C.BOOK)):
            if re.fullmatch(r"ch\d+\w*", ch):
                for root, _, names in os.walk(os.path.join(C.BOOK, ch)):
                    for n in names:
                        if n.endswith(".ymm"):
                            out.append("book/" + os.path.relpath(os.path.join(root, n), C.BOOK))
    return sorted(out)

def importers_of(rels):
    """module -> absolute paths of the programs that import it"""
    out = collections.defaultdict(list)
    ab = {C.src_path(r): r for r in rels}
    for r in rels:
        try:
            t = open(C.src_path(r), encoding="utf-8").read()
        except Exception:
            continue
        for x in C.local_imports(C.src_path(r), t):
            if x in ab and ab[x] != r:
                out[ab[x]].append(C.src_path(r))
    return out

def levels(rels):
    abspath = {C.src_path(r): r for r in rels}
    deps = {}
    for r in rels:
        try:
            t = open(C.src_path(r), encoding="utf-8").read()
        except Exception:
            t = ""
        deps[r] = [abspath[x] for x in C.local_imports(C.src_path(r), t) if x in abspath and abspath[x] != r]
    lv, out = {}, []
    def lev(r, stack=()):
        if r in lv:
            return lv[r]
        if r in stack:
            return 0
        lv[r] = 1 + max([lev(d, stack + (r,)) for d in deps[r]] or [-1])
        return lv[r]
    for r in rels:
        lev(r)
    byl = collections.defaultdict(list)
    for r in rels:
        byl[lv[r]].append(r)
    return [byl[k] for k in sorted(byl)]

def load(path):
    d = {}
    if os.path.exists(path):
        for line in open(path, encoding="utf-8"):
            p = line.rstrip("\n").split("\t")
            if len(p) >= 3 and p[0] != "source":
                d[p[0]] = p
    return d

# first checker error code -> status when the original program commits the violation itself (the VM raises or rebinds; strict refuses at compile time)
DYNAMIC = {"S0011": "deletes a variable", "S0012": "deletes a field", "S0018": "uses a name that is not defined", "S0026": "writes a const",
           "S0017": "gives a name a value of another type", "S0019": "calls with the wrong arguments", "S0028": "calls with arguments no signature takes",
           "S0020": "uses a member that does not exist", "S0021": "touches a private member", "S0033": "calls something that is not a function",
           "S0022": "uses an operator on the wrong types", "S0032": "indexes with the wrong type", "S0024": "uses a value that may be None",
           "S0006": "writes a type where none is allowed", "S0009": "assigns an undeclared field", "S0010": "assigns a method",
           "S0013": "has a C++ compile error", "S0025": "reaches the end of a typed function", "S0029": "uses a bad conversion",
           "S0048": "gives a task a reference that cannot cross (TransferError)", "S0049": "gives a task a FileStream (TransferError)", "S0050": "sends a closure with a reference (TransferError)"}

def classify(reason, o, text, later=()):
    """(status, reason) for a conversion that failed the checker. Rules are by the first checker error and what the ORIGINAL does."""
    m = re.match(r"checker: error\[(\w+) ([\w-]+)\]: (.*)", reason)
    if not m:
        m2 = re.match(r"checker: error\[([\w-]+)\]: (.*)", reason)       # errors without a code: duplicate-definition, nested-function-clash ...
        if m2 and re.search(r"^error\[%s\]" % re.escape(m2.group(1)), o[1], re.M):
            return "dynamic-by-purpose", "deliberate error test: the original fails with %s too (%s)" % (m2.group(1), m2.group(2)[:80])
        return "failed", reason
    code, name, msg = m.groups()
    oerr = re.search(r"^error\[(E\d+ \w+)\]", o[1], re.M)
    if code.startswith("E"):
        if oerr and oerr.group(1).split()[0] == code.split()[0]:
            return "dynamic-by-purpose", "deliberate error test: the original fails with %s too (%s)" % (oerr.group(1), msg[:80])
        return "failed", reason
    if code == "S0027":
        if "library" in msg or re.search(r"'[A-Z]\w*\.[A-Z]\w*'", msg):
            return "library", msg[:160]
        return "failed", reason
    if code == "S0030":
        return "failed", reason
    if code == "S0023" and "`[]`" in msg:
        return "dynamic-by-purpose", "an empty collection literal with no static element type: " + msg[:100]
    shows_error = bool(re.search(r"(?i)error|cannot|can't|invalid|not allowed|locked|const|missing|too (many|deep)|out of range|overflow|denied|unsupported|operand|mismatch|exception|failed|bad |illegal|unknown|undefined|no such|does not|doesn't|not (a|an|found|defined|allowed|supported|callable|valid)|wrong", o[0]))
    deliberate = o[2] != 0 or ("catch" in text and shows_error) or (code in ("S0011", "S0012") and "delete" in text)
    if deliberate and code in DYNAMIC and not (name == "type-mismatch" and not re.search(r"cannot assign|cannot initialise", msg)):
        extra = (" (the original ends with " + oerr.group(1) + ")") if oerr else " (the original catches an error and prints it)"
        return "dynamic-by-purpose", "the program %s: %s%s" % (DYNAMIC[code], msg[:100], extra)
    for e, msg2 in later:      # the first error is a missing annotation, a later one is a violation the program commits on purpose
        st2 = classify("checker: error[%s]: %s" % (e, msg2), o, text)
        if st2[0] == "dynamic-by-purpose":
            return st2[0], st2[1] + " [after a missing annotation the checker also reports it]"
    return "failed", reason

def diff_status(r):
    """the strict version passes the checker but prints something else: say why when the cause is a known one"""
    err, d = r.get("n_err", ""), " ".join(r.get("diff", []))
    if re.search(r"@(int|list|str|float|dict)|\[@", err):
        return ["dynamic-by-purpose", "no", "the program builds lists / dicts of references (@x values): a typed collection refuses them (VM TypeError: %s)" % err[:80]]
    if "NoType" in d or "resize() cannot grow a typed list" in err:
        return ["dynamic-by-purpose", "no", "the program shows NoType slots (resize / dead references): a typed list cannot hold them"]
    if re.search(r"(?i)\bline\b", d):
        return ["failed", "no", "output differs: the program prints line numbers and the pragma line moves it down one line (%s)" % d[:80]]
    return ["failed", "no", "output differs from the original (rc %d against %d): %s %s" % (r["n_rc"], r["o_rc"], d[:100], err[:80])]

def one(task):
    ymm, rel, hand, imps = task
    sp = C.src_path(rel)
    sf = C.strict_path(rel)
    try:
        text = open(sp, encoding="utf-8").read()
    except UnicodeDecodeError:
        return rel, ["skip", "no", "source is not UTF-8"]
    # the original on the VM
    with tempfile.TemporaryDirectory(dir=os.environ.get("TMPDIR")) as t:
        root_dir = os.path.dirname(sp)
        if imps:                      # a module: stage the whole root (the importers may be in the folder above)
            root_dir = C.BOOK + "/" + rel.split("/")[1] if rel.startswith("book/") else C.SRC_A
        C.stage(root_dir, t)
        base = os.path.basename(sp)
        if imps:
            base = os.path.relpath(sp, root_dir)
        o = C.run(ymm, [base], t)
        if o[2] == 124:
            return rel, ["skip", "no", "original times out (60 s)"]
        if hand:
            conv = open(sf, encoding="utf-8").read()
        elif re.match(r"\s*#mode\s*=\s*strict", text):
            conv = text
        else:
            try:
                conv = T.convert(ymm, text, os.path.join(t, os.path.dirname(base)),
                                 [(t, os.path.relpath(i, root_dir), base) for i in imps])
            except Exception as ex:
                return rel, ["failed", "no", "converter crash: %s" % str(ex)[:100]]
    if not any(l.startswith("#mode=strict") for l in conv.split("\n", 2)[:2]):
        conv = "#mode=strict\n" + conv
    os.makedirs(os.path.dirname(sf), exist_ok=True)
    open(sf, "w", encoding="utf-8").write(conv)
    r = C.verify(ymm, rel, sf)
    if r["checker"] is None and r["same"]:
        return rel, ["strict", r["nat"], r["nreason"]]
    if not hand:
        os.makedirs(os.path.dirname(os.path.join(FAIL, rel)), exist_ok=True)
        shutil.move(sf, os.path.join(FAIL, rel))
    if r["checker"] is not None:
        st, why = classify("checker: " + r["checker"][:300], o, text, r.get("all_errors", [])[1:] if re.match(r"error\[S000[145] ", r["checker"]) else ())
        mo = re.search(r"S000[45] [\w-]+\]: (?:parameter '(\w+)' of )?'(\w+)'", r["checker"])
        if mo and st == "failed":
            seen = (T.LAST_HINTS.get(threading.get_ident()) or {}).get((mo.group(2), mo.group(1) or "->"))
            if seen:
                why += " [the traced run saw: %s]" % ", ".join(seen)
            elif seen is not None:
                why += " [the traced run never reached it]"
        return rel, [st, "no", why[:200]]
    with tempfile.TemporaryDirectory(dir=os.environ.get("TMPDIR")) as t2:      # is the original itself deterministic?
        C.stage(os.path.dirname(sp), t2)
        again = C.run(ymm, [os.path.basename(sp)], t2)
    if (C.norm(again[0]), again[2]) != (C.norm(o[0]), o[2]):
        return rel, ["skip", "no", "output of the original differs between two runs (time, random or a timing line)"]
    return rel, diff_status(r)

def write_manifest(rows):
    with open(os.path.join(C.SE, "MANIFEST.tsv"), "w", encoding="utf-8") as f:
        f.write("source\tstatus\tnative\treason\n")
        for rel in sorted(rows):
            f.write("\t".join([rel] + rows[rel][:3]) + "\n")

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("-j", type=int, default=4)
    ap.add_argument("--ymm", default=os.path.join(C.REPO, "build", "release", "ymm"))
    ap.add_argument("--set", default="all")
    ap.add_argument("--only", default="")
    ap.add_argument("--failed", action="store_true", help="only the programs whose status is not strict / skip (after a converter change)")
    ap.add_argument("--reason", default="", help="only the programs whose manifest reason contains this text")
    ap.add_argument("--hand", action="store_true", help="also re-verify the hand-edited files")
    ap.add_argument("--status", default="", help="only the programs whose manifest status is exactly this (S15: `failed`)")
    a = ap.parse_args()
    ymm = os.path.abspath(a.ymm)
    os.makedirs(C.SE, exist_ok=True)
    rows = {k: v[1:] for k, v in load(os.path.join(C.SE, "MANIFEST.tsv")).items()}
    hand = set(l.strip() for l in open(os.path.join(C.SE, "HAND.txt"), encoding="utf-8")) if os.path.exists(os.path.join(C.SE, "HAND.txt")) else set()
    over = load(os.path.join(C.SE, "OVERRIDES.tsv"))
    todo = [r for r in listing(a.set) if a.only in r and (not a.failed or rows.get(r, ["failed"])[0] in ("failed", "dynamic-by-purpose", "library")) and a.reason in rows.get(r, ["", "", "", ""])[-1] and (not a.status or rows.get(r, [""])[0] == a.status)]
    for r in todo:
        if r in over:
            rows[r] = [over[r][1], "no", over[r][2]]
    todo = [r for r in todo if r not in over and (r not in hand or a.hand)]
    imps = importers_of(listing(a.set))
    n = 0
    for wave in levels(todo):
        with cf.ThreadPoolExecutor(min(a.j, 4)) as ex:
            for rel, row in ex.map(one, [(ymm, r, r in hand, imps.get(r, [])) for r in wave]):
                rows[rel] = row
                n += 1
        write_manifest(rows)
        print("wave done, %d/%d" % (n, len(todo)), file=sys.stderr, flush=True)
    write_manifest(rows)
    c = collections.Counter(r[0] for r in rows.values())
    print(dict(c), "native", sum(1 for r in rows.values() if r[0] == "strict" and r[1] == "yes"))

if __name__ == "__main__":
    main()
