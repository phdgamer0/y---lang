#!/usr/bin/env python3
"""Re-verify strict_examples/MANIFEST.tsv from scratch (stage S14).

For every row with status `strict`: the strict file exists, starts with `#mode=strict`, passes the checker (`ymm -c`), its stdout and exit status on
the VM equal the original's (stdin /dev/null, run in a private copy of the source's folder with the strict versions laid over it), and the native
flag / reason of `ymm --emit-cpp --strict-report` equal the manifest. Rows of other statuses are counted (`--all` also re-runs the original of
`skip` rows whose reason says timeout).
usage: scripts/strict_examples_check.py [-j N] [--ymm PATH] [--only SUBSTRING] [--all]
The sources: set A is `example programs/`, set B is the book examples (BOOK_EXAMPLES env, default ../ylang-book-work/examples next to the repo's parent).
"""
import argparse, collections, concurrent.futures as cf, contextlib, difflib, os, re, shutil, subprocess, sys, tempfile
import transpile_check as tc  # its places for heavy jobs

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(HERE)
SE = os.path.join(REPO, "strict_examples")
BOOK = os.environ.get("BOOK_EXAMPLES", "/home/phd/Desktop/CppStuff/Projects/y--lang/ylang-book-work/examples")
SRC_A = os.path.join(REPO, "example programs")

def src_path(rel):
    """manifest source path -> absolute path. `example programs/x` (A) or `book/chNN/x` (B)"""
    if rel.startswith("book/"):
        return os.path.join(BOOK, rel[5:])
    return os.path.join(REPO, rel)

# book files whose name is reserved on Windows (nul, con, aux, ...): their strict version is stored under another name
STRICT_RENAMES = {"book/ch01/p6/nul.ymm": "book/ch01/p6/nul_.ymm"}

def strict_path(rel):
    if rel.startswith("book/"):
        return os.path.join(SE, STRICT_RENAMES.get(rel, rel))
    return os.path.join(SE, "examples", rel[len("example programs/"):])

def stage(srcdir, dst):
    """private copy of a folder. Every file is copied: a link here let verify() write a strict version into the original"""
    os.makedirs(dst, exist_ok=True)
    for name in os.listdir(srcdir):
        s, d = os.path.join(srcdir, name), os.path.join(dst, name)
        try:
            if os.path.isdir(s) and not os.path.islink(s):
                stage(s, d)
            elif os.path.isfile(s):
                shutil.copyfile(s, d)
        except OSError:
            pass

def local_imports(path, text):
    d = os.path.dirname(path)
    deps = []
    for m in re.finditer(r'^\s*import\b[^\n"]*"([^"\n]+)"', text, re.M):
        p = os.path.normpath(os.path.join(d, m.group(1)))
        for cand in (p, p + ".ymm"):
            if os.path.isfile(cand):
                deps.append(cand)
    return deps

def overlay(sp, dst):
    """lay the strict versions of the modules the program imports (transitively) over the staged copy `dst` of its folder"""
    sdir = os.path.dirname(sp)
    seen, todo = set(), [sp]
    while todo:
        p = todo.pop()
        try:
            text = open(p, encoding="utf-8").read()
        except Exception:
            continue
        for q in local_imports(p, text):
            if q in seen:
                continue
            seen.add(q)
            todo.append(q)
            rel = os.path.relpath(q, os.path.dirname(BOOK) if False else (BOOK if q.startswith(BOOK) else REPO))
            sf = strict_path(("book/" + rel) if q.startswith(BOOK) else rel)
            d = os.path.join(dst, os.path.relpath(q, sdir))
            if os.path.exists(sf) and not d.startswith(dst + "/.."):
                os.makedirs(os.path.dirname(d), exist_ok=True)
                if os.path.islink(d) or os.path.exists(d):
                    os.remove(d)
                shutil.copyfile(sf, d)

def norm(out):
    return re.sub(r"Program finished successfully in \S+ seconds with code -?\d+\n?", "", out)

@contextlib.contextmanager
def fixed_tmp_lock(cwd, args):
    """Examples that write to a fixed /tmp path (/tmp/ymm_ch13e ...) must not run at the same time, in this or another process
    (the original and its strict copy, or two examples sharing a folder): one machine-wide lock around those runs (a fixed /tmp lock file: a per-process TMPDIR gave each caller its own lock, so concurrent checks of other worktrees still overlapped)."""
    try:
        with open(os.path.join(cwd, args[-1]), encoding="utf-8", errors="replace") as f:
            fixed = "/tmp/" in f.read()
    except (OSError, IndexError):
        fixed = False
    if not fixed or os.name != "posix":
        yield
        return
    import fcntl
    with open(os.path.join("/tmp", "ymm_fixed_tmp.lock"), "w") as lk:
        fcntl.flock(lk, fcntl.LOCK_EX)
        yield

def run(ymm, args, cwd, timeout=60):
    with fixed_tmp_lock(cwd, args):
        return _run(ymm, args, cwd, timeout)

def _run(ymm, args, cwd, timeout):
    try:
        with tc.SLOTS:
            r = subprocess.run([ymm] + args, cwd=cwd, capture_output=True, text=True, timeout=timeout, stdin=subprocess.DEVNULL, errors="replace", env=tc.in_slot())
        return r.stdout, r.stderr, r.returncode
    except subprocess.TimeoutExpired:
        return "", "timeout", 124

def native_of(ymm, args, cwd):
    o, e, rc = run(ymm, ["--emit-cpp", "--strict-report"] + args + ["-o", "/dev/null"], cwd)
    m = re.search(r"^strict-native: (yes|no)(?:: (.*))?$", o + "\n" + e, re.M)
    if not m:
        return "no", "no strict-native line: " + (e.strip().split("\n")[0] if e.strip() else "rc %d" % rc)[:100]
    return m.group(1), (m.group(2) or "").strip()

def verify(ymm, rel, strict_file, orig_cache=None):
    """returns dict: checker (None or first error text), same (bool), native, nreason, o_rc, n_rc, orig_timeout"""
    sp = src_path(rel)
    sdir = os.path.dirname(sp)
    base = os.path.basename(sp)
    res = {}
    with tempfile.TemporaryDirectory(dir=os.environ.get("TMPDIR")) as t:
        a, b = os.path.join(t, "a"), os.path.join(t, "b")
        stage(sdir, a)
        stage(sdir, b)
        overlay(sp, b)
        shutil.copyfile(strict_file, os.path.join(b, base))
        o1 = run(ymm, [base], a)
        res["orig_timeout"] = o1[2] == 124 and o1[1] == "timeout"
        res["o_rc"] = o1[2]
        c = run(ymm, ["-c", base], b)
        res["checker"] = None if c[2] == 0 else (re.search(r"^error.*", c[1], re.M) or re.search(r".+", c[1] or "rc %d" % c[2])).group(0)
        res["all_errors"] = re.findall(r"^error\[(\w+ [\w-]+|[\w-]+)\]: (.*)", c[1], re.M)
        res["checker_code"] = (re.findall(r"^error\[(S\d+ [\w-]+)\]", c[1], re.M) or [None])[0]
        if res["checker"] is None:
            o2 = run(ymm, [base], b)
            res["n_rc"] = o2[2]
            res["same"] = norm(o1[0]) == norm(o2[0]) and o1[2] == o2[2]
            res["n_err"] = o2[1].strip().split("\n")[0][:160] if o2[1].strip() else ""
            res["diff"] = [l for l in difflib.unified_diff(norm(o1[0]).split("\n"), norm(o2[0]).split("\n"), lineterm="", n=0)
                           if not l.startswith(("---", "+++", "@@"))][:4]
            res["nat"], res["nreason"] = native_of(ymm, [base], b)
            res["nreason"] = re.sub(r" \(file [^()]*\)$", "", res["nreason"] or "")   # the manifest row names the file already
        else:
            res["same"] = False
    return res

def read_manifest():
    rows = []
    with open(os.path.join(SE, "MANIFEST.tsv"), encoding="utf-8") as f:
        for line in f:
            p = line.rstrip("\n").split("\t")
            if len(p) >= 4 and p[0] != "source":
                rows.append(p[:4])
    return rows

def chapter(rel):
    m = re.match(r"book/(\w+)/", rel)
    return m.group(1) if m else "A"

def check_row(args):
    ymm, row, allf = args
    rel, status, nat, reason = row
    if status == "strict":
        sf = strict_path(rel)
        if not os.path.exists(sf):
            return row, "missing strict file"
        with open(sf, encoding="utf-8") as f:
            l1 = f.readline()
            if not (l1.startswith("#mode=strict") or (l1.startswith("#!") and f.readline().startswith("#mode=strict"))):     # a shebang must stay first
                return row, "no #mode=strict first line"
        try:
            r = verify(ymm, rel, sf)
        except Exception as ex:
            return row, "verify crashed: %s" % ex
        if r["checker"]:
            return row, "checker: " + r["checker"]
        if not r["same"]:
            return row, "output or exit status differs from the original"
        if r["nat"] != nat or (nat == "no" and r["nreason"] != reason):
            return row, "native: now %s %s, manifest %s %s" % (r["nat"], r["nreason"], nat, reason)
        return row, None
    if allf and status == "skip" and "timeout" in reason:
        sp = src_path(rel)
        with tempfile.TemporaryDirectory(dir=os.environ.get("TMPDIR")) as t:
            stage(os.path.dirname(sp), t)
            o = run(ymm, [os.path.basename(sp)], t)
        return row, None if o[2] == 124 else "original does not time out (rc %d)" % o[2]
    return row, None

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("-j", type=int, default=4)
    ap.add_argument("--ymm", default=os.path.join(REPO, "build", "release", "ymm"))
    ap.add_argument("--only", default="")
    ap.add_argument("--all", action="store_true")
    a = ap.parse_args()
    ymm = os.path.abspath(a.ymm)
    rows = [r for r in read_manifest() if a.only in r[0]]
    bad = []
    with cf.ThreadPoolExecutor(min(a.j, 4) if a.j > 4 else a.j) as ex:
        for row, err in ex.map(check_row, [(ymm, r, a.all) for r in rows]):
            if err:
                bad.append((row, err))
    for row, err in bad:
        print("FAIL", row[0], "|", err)
    tab = collections.defaultdict(collections.Counter)
    for rel, st, nat, _ in rows:
        c = tab[chapter(rel)]
        c["total"] += 1
        c[st] += 1
        if st == "strict" and nat == "yes":
            c["native"] += 1
    cols = ["total", "strict", "native", "dynamic-by-purpose", "library", "skip", "failed"]
    print("%-8s" % "set" + "".join("%20s" % c if c == "dynamic-by-purpose" else "%9s" % c for c in cols))
    tot = collections.Counter()
    for k in sorted(tab, key=lambda s: (s != "A", s)):
        print("%-8s" % k + "".join(("%20d" if c == "dynamic-by-purpose" else "%9d") % tab[k][c] for c in cols))
        if k != "A" or True:
            tot.update(tab[k])
    print("%-8s" % "ALL" + "".join(("%20d" if c == "dynamic-by-purpose" else "%9d") % tot[c] for c in cols))
    print("%d rows checked, %d verification failures" % (len(rows), len(bad)))
    sys.exit(1 if bad else 0)

if __name__ == "__main__":
    main()
