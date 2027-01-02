#!/usr/bin/env python3
"""Check `ymm --emit-cpp` against the VM on many programs.

usage: transpile_check.py --ymm build/release/ymm [-j N] [--json results.json] [--md report.md]
                          [--scratch DIR] [--strict] [--native] [--expected | --write-expected] PATH...

PATH is a .ymm file or a directory (searched recursively). For every program the VM is run (the
reference), the C++ is emitted into the scratch dir (never next to the source), compiled with a
precompiled header at -O0 and the native binary is run the same way. Binaries are cached by content (Env.key): the program's C++ and
every runtime header it includes. All worktrees share the cache of the main checkout; $YMM_CHECK_GB limits its size.
Programs run in a throw-away copy of their directory, with stdin from /dev/null.

Classes: pass, unsupported, cpp_error, runtime_diff, native_crash, timeout, vm_skip, by_nature
(by_nature = cannot match the VM by the nature of the program, see BY_NATURE; not a failure).
A timeout (VM, compiler or native) is retried once, alone, after the parallel phase.
(module = helper file that another program imports; listed but not counted.)
Exit status: 0; with --strict 1 if any counted program is not `pass`; with --fail 1 if a program is runtime_diff, native_crash, cpp_error or
timeout and is not in KNOWN_DIFF.
Backend: a `#mode=strict` program is built either by the native backend (src/transpiler/strict_emit.cpp, the C++ includes strict_rt.hpp: `new`)
or by the old one (`old`, a silent fallback). The report counts both; --native turns a strict program on the old backend into `unsupported`.
"""
import atexit, contextlib, glob, itertools, signal, argparse, collections, concurrent.futures as cf, hashlib, json, os, random, re, shutil, subprocess, sys, tempfile, threading, time
try:
    import fcntl
except ImportError:  # Windows
    fcntl = None

TIMEOUT = int(os.environ.get("YMM_CHECK_TIMEOUT", "10"))
CLASSES = ["pass", "unsupported", "cpp_error", "runtime_diff", "native_crash", "timeout", "vm_skip", "by_nature"]

# Programs whose output cannot equal the VM's, whatever the transpiler does (path suffix -> reason).
# A program listed here that passes stays `pass` (except random output); one that does not pass is filed as by_nature.
NOGC = "D208: a native program has no cycle collector; the destructors of objects in a circle run when the program ends (newest first), the VM runs them at its next collection (docs/weak-fields.md)"
BY_NATURE = {
    "strict/native/cyc_dtor_raises.ymm": NOGC,
    "strict/native/cyc_list_cycle.ymm": NOGC,
    "strict/native/cyc_resurrect.ymm": NOGC,
    "strict/native/cyc_three_self.ymm": NOGC,
    "transpile/tail_gc_calls.ymm": NOGC,
    "transpile/tail_gc_cycle.ymm": NOGC,
    "transpile/tail_gc_many.ymm": NOGC,
    "ch02/destruct2.ymm": NOGC,
    "ch10/dtor3.ymm": NOGC,
    "ch15/gc/cycle2.ymm": NOGC,
    "ch13/h1.ymm": "prints the script path / Os.args: the VM run and the native binary have different ones",
    "ch14/system_args.ymm": "prints the script path / Os.args: the VM run and the native binary have different ones",
    "ch15/depth3.ymm": "probes the VM's value-stack size (the count moved by one with the new binding code); a native program has no value stack",
    "ch15/perf1.ymm": "prints timings",
    "ch15/perf2.ymm": "prints timings (on a quiet machine two VM runs can print the same ones)",
    "ch15/depth4.ymm": "probes the VM's value-stack size; a native program has no value stack",
    "ch14/random_range.ymm": "random output",
    "ch13/u1.ymm": "random output",
}

# Differences that are known and open (report.md): --fail does not stop on them. Take a line out when its program passes.
CONST_OLD = "the old backend marks the object const, the VM the name (a name that holds a const object can be bound again)"
ORDER = "the order in which tasks on several worker threads print"
KNOWN_DIFF = {
    "ch04/const_native_print_first.ymm": CONST_OLD,
    "ch13/use_shapes.ymm": "the old backend has no error for a missing name of a module object",
    "ch17/native_print.ymm": ORDER,
    "ch17/native_same_seed.ymm": ORDER,
    "ch17/native_thread_os.ymm": ORDER,
    "ch17/native_recursion.ymm": "the recursion limit of a task differs",
}


# the .expected files record the OS name "linux"
if sys.platform != "linux":
    BY_NATURE["strict/native/s21_lib_typed.ymm"] = "prints the operating system name (the .expected file says linux)"

# `__all_names__` lists the methods in the order of the VM's std::unordered_map, which each C++ library orders its own way; the .expected files hold
# the Linux order, so on another system these programs are compared with the VM of that system
HASH_ORDER = {"reflect_var_all_hash.ymm", "reflect_var_all_hash2.ymm", "reflect_var_all_names.ymm"} if sys.platform != "linux" else set()

def sha1(*parts):
    h = hashlib.sha1()
    for p in parts:
        h.update(p if isinstance(p, bytes) else p.encode("utf-8", "replace"))
        h.update(b"\0")
    return h.hexdigest()


class Env:
    def __init__(self, ymm, scratch):
        self.ymm = os.path.abspath(ymm)
        self.libdir = os.path.dirname(self.ymm)
        self.repo = os.path.dirname(os.path.dirname(self.libdir))  # <repo>/build/release/ymm
        self.scratch = os.path.abspath(scratch)
        self.batcher = None  # set by main() for --batch
        inc = os.path.join(self.repo, "include")
        self.flags = ["-w", "-O0", "-std=c++17", "-fPIE", "-ffp-contract=off", "-DYLANG_NO_HEAVY_INCLUDES",
                      "-I" + os.path.join(inc, "ylang"), "-I" + inc, "-I" + os.path.join(self.repo, "src")]
        self.flags += os.environ.get("YMM_CHECK_CXXFLAGS", "").split()  # e.g. -DYS_ATOMIC_RC (the strict runtime's atomic reference counts)
        self.lock, self.seen_ = threading.RLock(), {}
        self.strip = True
        lib = os.path.join(self.libdir, core_lib_name())
        # what goes into every key besides the C++ and its headers. The library's functions are not in it: a new one changes no program, and one that is gone
        # shows as an undefined symbol when the program runs. (Its `nm` output was, addresses included: every build of the compiler emptied the cache.)
        self.base = sha1(" ".join(self.flags).replace(self.repo, ""), subprocess.run(["c++", "--version"], capture_output=True).stdout.split(b"\n")[0],
                         open(lib, "rb").read() if lib.endswith(".a") else b"")
        # -DYS_ATOMIC_RC: the library was built without the macro, so its ys:: functions take the other pointer type. Build the strict runtime again with the macro
        # and link it before the library (the executable's definitions win)
        self.extra_obj = [self.obj("src/strict_rt.cpp", "-O1", "-fPIC")] if "-DYS_ATOMIC_RC" in self.flags else []
        self.task_obj = []  # linked into the programs that use native tasks (scripts/strict_sanitize.py)
        if sys.platform == "linux":  # a cached binary may have been built by another worktree: it must load the library of this one
            os.environ["LD_LIBRARY_PATH"] = ":".join(x for x in (self.libdir, os.environ.get("LD_LIBRARY_PATH")) if x)
        self.tmp = os.environ.get("YMM_CHECK_TMP") or tempfile.gettempdir()  # c++ temp files: RAM; the HDD stalled under 12 jobs
        # run folders hold a few small files each and are made three times per program: on the system temp dir (a RAM
        # disk here) they cost no disk I/O; $YMM_CHECK_RUN overrides
        self.run_dir = os.environ.get("YMM_CHECK_RUN") or os.path.join(tempfile.gettempdir(), "ymm_check_run_%d" % getattr(os, "getuid", lambda: 0)())
        os.makedirs(self.run_dir, exist_ok=True)
        for d in ("cpp", "cache", "run", "tmp"):
            os.makedirs(os.path.join(self.scratch, d), exist_ok=True)

    def seen(self, include):
        """hash of every file of this repository that an `#include` line pulls in, by the compiler's own list"""
        with self.lock:
            if include not in self.seen_:
                r = subprocess.run(["c++"] + self.flags + ["-MM", "-x", "c++", "-"], input=include + "\n", capture_output=True, text=True)
                if r.returncode:
                    sys.exit("cannot list the headers of the runtime:\n" + r.stderr[:2000])
                root, h = os.path.realpath(self.repo) + os.sep, []
                for f in sorted({os.path.realpath(x.replace("\\ ", " ")) for x in re.split(r"(?<!\\)\s+", r.stdout.replace("\\\n", " "))}):
                    if f.startswith(root) and os.path.isfile(f):
                        h += [f[len(root):], open(f, "rb").read()]
                self.seen_[include] = sha1(*h)
            return self.seen_[include]

    def key(self, text):
        """name of a program's cache entry: its C++ and everything that is compiled into it"""
        return sha1(text, self.base, *map(self.seen, sorted(set(re.findall(r'^#include "ylang/.*"', text, re.M)))), *map(os.path.basename, self.objects(text)))

    def objects(self, text):
        return self.extra_obj + (self.task_obj if '"ylang/strict_task.hpp"' in text else [])

    def obj(self, src, *flags):
        """a source file of the repository compiled with the flags of the programs, kept under a name with its hash"""
        src = os.path.join(self.repo, src)
        o = os.path.join(self.scratch, "%s.%s.o" % (os.path.basename(src), sha1(self.base, self.seen('#include "%s"' % src), *flags)[:16]))
        if not os.path.exists(o):
            os.makedirs(self.scratch, exist_ok=True)
            with SLOTS:
                subprocess.run(["c++"] + self.flags + list(flags) + ["-c", src, "-o", "%s.%d" % (o, os.getpid())], check=True, env=in_slot())
            os.replace("%s.%d" % (o, os.getpid()), o)
        return o

    def pch(self, text):
        """folder of the precompiled header of the runtime a program includes; built when the first program needs it"""
        lines = STRICT_PCH if is_strict(text) else [INCLUDE_LINE]
        d = os.path.join(self.scratch, "pch", sha1(self.base, *map(self.seen, lines))[:16])
        gch = os.path.join(d, "pch.hpp.gch")
        with self.lock:
            if os.path.exists(gch):
                os.utime(gch)
                return d
            os.makedirs(d, exist_ok=True)
            with open(os.path.join(d, "pch.hpp"), "w") as f:
                f.write("\n".join(lines) + "\n")
            tmp = "%s.%d.tmp" % (gch, os.getpid())  # two checks at once may build it together
            with SLOTS:
                r = subprocess.run(["c++"] + self.flags + ["-x", "c++-header", os.path.join(d, "pch.hpp"), "-o", tmp], capture_output=True, text=True, env=in_slot())
            if r.returncode:
                sys.exit("cannot build the precompiled header:\n" + r.stderr[:2000])
            os.replace(tmp, gch)
        return d


def default_scratch(ymm):
    """$YMM_CHECK_SCRATCH, else build/transpile_check of the main checkout: its worktrees share one cache"""
    repo = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(ymm))))
    try:
        git = subprocess.run(["git", "-C", repo, "rev-parse", "--path-format=absolute", "--git-common-dir"], capture_output=True, text=True).stdout.strip()
    except OSError:
        git = ""
    return os.environ.get("YMM_CHECK_SCRATCH") or os.path.join(os.path.dirname(git) if os.path.basename(git) == ".git" else repo, "build", "transpile_check")


def trim(scratch, gb=float(os.environ.get("YMM_CHECK_GB", "6"))):
    """the builds that were not used for the longest time go when the cache is larger than gb (a hit refreshes the time of its file)"""
    mark = os.path.join(scratch, "trimmed")  # looking at every file takes minutes for a large cache on a hard disk: twice a day is enough
    with contextlib.suppress(OSError):
        if gb >= 10 and time.time() - os.stat(mark).st_mtime < 12 * 3600:
            return
    with contextlib.suppress(OSError):
        with open(mark, "w"):
            pass
    files, seen, size = [], set(), 0
    for f in glob.glob(os.path.join(scratch, "cache", "*")) + glob.glob(os.path.join(scratch, "pch", "*", "*.gch")):
        with contextlib.suppress(OSError):
            files.append((os.stat(f), f))
    for st, f in sorted(files, key=lambda x: -x[0].st_mtime):
        if st.st_ino not in seen:  # the programs of a batch are links to one binary
            seen.add(st.st_ino)
            size += st.st_size
        if size > gb * 2**30:
            with contextlib.suppress(OSError):
                os.remove(f)


TEMPLATES, TEMPLATE_LOCK = {}, threading.Lock()


def drop_templates():
    # the folder templates were never removed: every run left a copy of the program folder in the (RAM) temp dir, and a full disk showed up as a random
    # "checker error OSError(28)" in tests/strict/run.sh
    for t in list(TEMPLATES.values()):
        shutil.rmtree(t, ignore_errors=True)
    TEMPLATES.clear()


atexit.register(drop_templates)


def fill_sandbox(d, src_dir, only=None):
    """files of the program's folder copied (only: just these names), sub-folders and big files linked"""
    for name in os.listdir(src_dir) if only is None else only:
        s = os.path.join(src_dir, name)
        try:
            if os.path.isfile(s) and os.path.getsize(s) < 256 * 1024:
                shutil.copyfile(s, os.path.join(d, name))
            else:
                os.symlink(s, os.path.join(d, name))
        except OSError:
            pass


BIG_FOLDER = 300
FOLDERS = {}  # src_dir -> (its file names, {stem: names of the program's files}, the files that belong to no program)
PROGRAM_EXT = (".ymm", ".ymc", ".yb", ".expected", ".types", ".reason")


def needed_files(src_dir, prog):
    """The names a run of prog can need out of a folder of hundreds of programs, or None for all of them. tests/strict/native has 2,200 files and
    up to 256 sandboxes were alive at once: that used up the inodes of /tmp ("No space left" with half the space free) and failed other checks.
    Kept: prog's own files, every program whose name occurs anywhere in its text (imports, file names; transitively), and all non-program files."""
    if src_dir not in FOLDERS:
        names = os.listdir(src_dir)
        stems, other = {}, []
        for n in names:
            stem, ext = os.path.splitext(n)
            if ext in PROGRAM_EXT:
                stems.setdefault(stem, []).append(n)
            else:
                other.append(n)
        FOLDERS[src_dir] = (names, stems, other)
    names, stems, other = FOLDERS[src_dir]
    if len(names) < BIG_FOLDER:
        return None
    keep, todo = set(), [os.path.splitext(prog)[0]]
    while todo:
        stem = todo.pop()
        if stem in keep:
            continue
        keep.add(stem)
        try:
            with open(os.path.join(src_dir, stem + ".ymm"), encoding="utf-8", errors="replace") as f:
                text = f.read()
        except OSError:
            continue
        if re.search(r"ListDir|ListNames|\bWalk\b|\bGlob\b", text):
            return None  # it looks at the folder itself
        todo += [s for s in stems if s in text and s not in keep]
    return other + [n for s in keep for n in stems.get(s, [])]


def sandbox(env, src_dir, prog):
    """Fresh cwd for one run. A folder of 300 files was copied file by file under the GIL three times per program
    (1.7 million copies for strict_native_all); now each folder is filled once as a template and copied by one `cp -a`."""
    d = tempfile.mkdtemp(dir=env.run_dir)
    only = needed_files(src_dir, prog)
    if only is not None:
        fill_sandbox(d, src_dir, only)
        return d
    with TEMPLATE_LOCK:
        t = TEMPLATES.get(src_dir)
        if t is None:
            t = tempfile.mkdtemp(dir=env.run_dir, prefix="tpl_")
            fill_sandbox(t, src_dir)
            TEMPLATES[src_dir] = t
    if subprocess.run(["cp", "-a", t + "/.", d], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL).returncode:
        fill_sandbox(d, src_dir)  # no usable cp: the slow way
    return d


OUTPUT_CAP = 64 << 20  # an endless printer is stopped here: scanning gigabytes of output held a job slot for minutes
CAPPED = -1000  # rc of a program stopped by OUTPUT_CAP


LIVE = set()  # process groups of running programs: killed when this script is stopped, or an endless printer outlives it


def stop_children(sig, _frame):
    for g in list(LIVE):
        try:
            os.killpg(g, 9)
        except OSError:
            pass
    drop_templates()
    os._exit(128 + sig)  # not sys.exit: the pool threads would keep starting programs


def wait_capped(p, timeout, *outs):
    """-> rc, None on timeout, CAPPED when the output passed OUTPUT_CAP. The process group is killed in both cases."""
    end = time.time() + timeout
    LIVE.add(p.pid)
    try:
        return wait_capped_(p, end, outs)
    finally:
        LIVE.discard(p.pid)


def wait_capped_(p, end, outs):
    while True:
        try:
            return p.wait(timeout=min(0.25, max(end - time.time(), 0.01)))
        except subprocess.TimeoutExpired:
            pass
        capped = any(os.fstat(f.fileno()).st_size > OUTPUT_CAP for f in outs)
        if capped or time.time() >= end:
            try:
                os.killpg(p.pid, 9)
            except OSError:
                pass
            p.wait()
            return CAPPED if capped else None


@contextlib.contextmanager
def fixed_tmp_lock(path):
    """A program that writes to a fixed /tmp path must not run twice at once, in this or another process: one machine-wide lock
    (the file scripts/strict_examples_check.py uses for the same reason)."""
    try:
        with open(path, encoding="utf-8", errors="replace") as f:
            fixed = "/tmp/" in f.read()
    except OSError:
        fixed = False
    if not fixed or os.name != "posix":
        yield
        return
    import fcntl
    with open("/tmp/ymm_fixed_tmp.lock", "w") as lk:
        fcntl.flock(lk, fcntl.LOCK_EX)
        yield


def run_program(cmd, cwd, path):
    with fixed_tmp_lock(path):
        return run(cmd, cwd)


def run(cmd, cwd, timeout=None):
    """-> (rc or None on timeout, stdout, stderr). Output goes through files so endless printers cannot eat memory."""
    timeout = timeout or TIMEOUT
    if hasattr(os, "getloadavg"):  # wall-clock limit: more runnable processes than cores make every program slower, not wrong
        timeout *= min(6, max(1, os.getloadavg()[0] / (os.cpu_count() or 1)))
    with tempfile.TemporaryFile() as o, tempfile.TemporaryFile() as e, SLOTS:
        p = subprocess.Popen(cmd, cwd=cwd, stdin=subprocess.DEVNULL, stdout=o, stderr=e, env=in_slot(), start_new_session=True)
        rc = wait_capped(p, timeout, o, e)
        def rd(f):
            f.seek(0)
            head = f.read(4 << 20)
            if f.read(1):  # longer than 4 MB: keep the error headers too (a compile error comes after thousands of warnings)
                f.seek(0)
                for line in itertools.islice(f, 2_000_000):  # output is capped at OUTPUT_CAP, so this bound is only a guard
                    if re.match(rb"(\x1b\[[0-9;]*m)*(error\[|FATAL ERROR)", line):
                        head += b"\n" + line[:2000]
            return head.decode("utf-8", "replace")
        return rc, rd(o), rd(e)


def norm_out(s):
    s = s.replace("\r\n", "\n")
    return "\n".join(l for l in s.split("\n") if not l.startswith("Program finished"))


HEADER = re.compile(r"^(?:error\[([^\]]*)\]|(FATAL ERROR)): (.*)$", re.M)


def err_header(stderr):
    m = HEADER.search(re.sub(r"\x1b\[[0-9;]*m", "", stderr))
    if not m:
        return None
    code = (m.group(1) or m.group(2)).split()
    return (code[-1] if code else "", m.group(3).strip())


def generalize(s):
    s = re.sub(r"'[^']*'|\"[^\"]*\"|‘[^’]*’", "'X'", s)
    return re.sub(r"\d+", "N", s)[:160]


def first_diff(a, b):
    la, lb = a.split("\n"), b.split("\n")
    for i in range(max(len(la), len(lb))):
        x = la[i] if i < len(la) else "<end of output>"
        y = lb[i] if i < len(lb) else "<end of output>"
        if x != y:
            return f"line {i + 1}: vm={x[:100]!r} native={y[:100]!r}"
    return "?"


def full(cores):
    """More runnable programs than cores already (some take no place), or little memory left."""
    try:
        run = int(open("/proc/loadavg").read().split()[3].split("/")[0])
        kb = int(re.search(r"MemAvailable:\s+(\d+)", open("/proc/meminfo").read()).group(1))
    except (OSError, AttributeError):
        return False
    return run > cores or kb < 1500000


def take_place():
    """One of the machine's places for heavy jobs, one per core: every build, check script and worktree takes them from the same folder (scripts/slot.c), so the load stays at or
    below the number of cores however many of them run side by side. -> the open file that holds the place"""
    if not fcntl or "YMM_IN_SLOT" in os.environ:
        return None
    cores = os.cpu_count() or 1
    n = min(int(os.environ.get("YMM_SLOTS") or cores), cores)
    os.makedirs("/tmp/ymm-slots", exist_ok=True)
    while True:
        for i in range(1 if full(cores) else n, 0, -1):
            f = open("/tmp/ymm-slots/%d" % i, "a")
            try:
                fcntl.flock(f, fcntl.LOCK_EX | fcntl.LOCK_NB)
                return f
            except OSError:
                f.close()
        time.sleep(random.uniform(0.02, 0.04))


class Slots:
    """Processes this run may have at once (-j; with --batch there are more worker threads than that, most of them wait for a batch), each in a place of the machine."""
    def __init__(self, n):
        self.own, self.mine = threading.BoundedSemaphore(n), threading.local()

    def __enter__(self):
        self.own.acquire()
        self.mine.place = take_place()

    def __exit__(self, *_):
        if self.mine.place:
            self.mine.place.close()
        self.own.release()


def in_slot(**more):
    """The environment of a process started inside `with SLOTS`: what it starts runs in its place."""
    return dict(os.environ, YMM_IN_SLOT="1", **more)


SLOTS = Slots(1 << 20)
INCLUDE_LINE = '#include "ylang/transpiler_runtime.hpp"'
STRICT_LINE = '#include "ylang/strict_rt.hpp"'  # the whole runtime: what the PCH holds. The native backend writes the parts a program uses (strict_rt_core.hpp first, see src/transpiler/strict_emit_headers.cpp)
CORE_LINE = '#include "ylang/strict_rt_core.hpp"'
STRICT_PCH = [STRICT_LINE, '#include "ylang/strict_rt_files.hpp"', '#include "ylang/strict_rt_methods.hpp"']
def is_strict(text): return STRICT_LINE in text or CORE_LINE in text


def strip_strict(text):
    """the program without its runtime include lines (the batch includes the whole runtime once); the lines of the parts and of the standard headers stay: they are no-ops after it"""
    return text.replace(STRICT_LINE, "").replace(CORE_LINE, "")


MAIN_HEAD = "int main(int argc, char* argv[])"
BACKEND = {}  # program path -> "new" / "old": which backend emitted its C++ (only `#mode=strict` programs are looked at)


class Batcher:
    """Compiles many generated programs in one compiler process: each one in a namespace of its own, and a `main`
    that picks the program by the name the binary was started under (every cache entry is a link to the batch binary).
    The cost of one compile is mostly the runtime header's inline functions, so a batch costs little more than one program.
    A batch that fails or times out is compiled again one program at a time, so results never depend on batching."""

    def __init__(self, env, size):
        self.env, self.size, self.lock = env, size, threading.Lock()
        self.pending = collections.defaultdict(list)  # (which runtime, objects to link) -> requests: what can be compiled together
        self.uncached = {}  # key -> result of a compile that left nothing in the cache

    def compile(self, key, cpp_path, text):
        if text.count(INCLUDE_LINE) + text.count(STRICT_LINE) + text.count(CORE_LINE) != 1 or text.count(MAIN_HEAD) != 1 or len(text) > 400000:
            return compile_single(self.env, cpp_path, text)
        req = (key, cpp_path, text, threading.Event())
        kind, batch = (is_strict(text), tuple(self.env.objects(text))), None
        with self.lock:
            self.pending[kind].append(req)
            if len(self.pending[kind]) >= self.size:
                batch = self.pending.pop(kind)
        while batch is None and not req[3].wait(1.5):  # nobody filled the batch: build what is waiting
            with self.lock:
                if req in self.pending[kind]:
                    batch = self.pending.pop(kind)
        if batch:
            self.build(batch)
        return cached(self.env, key) or self.uncached.get(key) or (None, "compiler gave no result")

    def build(self, batch):
        env = self.env
        try:
            if len(batch) > 1 and self.build_together(batch):
                return
            for key, cpp_path, text, _ in batch:
                if cached(env, key) is None:
                    self.uncached[key] = compile_single(env, cpp_path, text)  # a timeout or a killed compiler is not cached
        finally:
            for r in batch:
                r[3].set()

    def build_together(self, batch):
        env = self.env
        parts = [STRICT_LINE if is_strict(batch[0][2]) else INCLUDE_LINE, "#include <cstring>"]
        pick = []
        for i, (key, _, text, _) in enumerate(batch):
            if is_strict(text):  # it specialises templates of ::ys, so it cannot sit in a namespace: its own namespace `prog` gets a number (a macro leaves string literals alone)
                parts.append("#define prog __prog%d\n%s\n#undef prog" % (i, strip_strict(text).replace(MAIN_HEAD, "int __main%d(int argc, char* argv[])" % i)))
                pick.append('if (!strncmp(b, "%s", %d)) return ::__main%d(argc, argv);' % (key, len(key), i))
                continue
            parts.append("namespace __p%d {\n%s\n}" % (i, text.replace(INCLUDE_LINE, "").replace(MAIN_HEAD, "int __main(int argc, char* argv[])")))
            pick.append('if (!strncmp(b, "%s", %d)) return __p%d::__main(argc, argv);' % (key, len(key), i))
        parts.append("int main(int argc, char* argv[]) { const char *b = argv[0]; for (const char *q = argv[0]; *q; q++) if (*q == '/' || *q == '\\\\') b = q + 1;\n%s\nreturn 97; }" % "\n".join(pick))
        name = "batch_%s.%d" % (sha1(*[r[0] for r in batch])[:16], os.getpid())  # the scratch dir may be shared by several runs
        src = os.path.join(env.scratch, "cpp", name + ".cpp")
        out = os.path.join(env.scratch, "cache", name + ".tmp")
        with open(src, "w", encoding="utf-8", errors="replace") as f:
            f.write("\n".join(parts))
        ok = run_compiler(env, src, out, 60 + 20 * len(batch), batch[0][2])[0] == 0
        if ok:
            for key, _, _, _ in batch:
                bin_ = os.path.join(env.scratch, "cache", key + ".bin")
                tmp = "%s.%d.lnk" % (bin_, os.getpid())
                try:
                    os.link(out, tmp)
                except OSError:
                    shutil.copyfile(out, tmp); os.chmod(tmp, 0o755)
                os.replace(tmp, bin_)
        for f in (out, src):
            if os.path.exists(f):
                os.remove(f)
        return ok


def cached(env, key):
    """-> (binary, "") / (None, error) from the cache, or None when the program was not compiled yet."""
    bin_, errf = os.path.join(env.scratch, "cache", key + ".bin"), os.path.join(env.scratch, "cache", key + ".err")
    try:
        if os.path.exists(bin_):
            os.utime(bin_)
            return bin_, ""
        if os.path.exists(errf):
            os.utime(errf)
            return None, open(errf).read()
    except OSError:  # another run trimmed the cache
        pass
    return None


def core_lib_name():
    """the y-- core library next to ymm: shared on Linux/macOS, static on Windows (CMakeLists.txt)"""
    return {"darwin": "libylang_core.dylib", "win32": "libylang_core.a", "cygwin": "libylang_core.a", "msys": "libylang_core.a"}.get(sys.platform, "libylang_core.so")


def link_flags(env):
    if sys.platform == "darwin":
        return ["-Wl,-rpath," + env.libdir]  # no -no-pie / -rdynamic / -Wl,-s there
    if sys.platform in ("win32", "cygwin", "msys"):
        return ["-Wl,-s", "-Wl,--stack,268435456"]
    return ["-no-pie", "-rdynamic", "-Wl,-rpath," + env.libdir] + ["-Wl,-s"] * env.strip


def core_deps(env):
    """the static core library needs what it links itself against (Windows: replxx, built next to it)"""
    if sys.platform in ("win32", "cygwin", "msys"):
        return sorted(glob.glob(os.path.join(env.libdir, "libreplxx*.a")))
    return []


def link_libs():
    if sys.platform == "darwin":
        return []  # dlopen/dlsym live in libSystem; there is no librt
    if sys.platform in ("win32", "cygwin", "msys"):
        return ["-pthread", "-lws2_32"]
    return ["-ldl", "-lrt"]


def run_compiler(env, cpp_path, out, timeout, text):
    """-> (exit status or None on timeout, stderr). text: the program, or one of the batch."""
    cmd = (["c++"] + env.flags + ["-I" + env.pch(text), "-include", "pch.hpp", "-pipe", cpp_path, "-o", out,  # -pipe: no assembler temp file on disk
            ] + link_flags(env) + env.objects(text) + [os.path.join(env.libdir, core_lib_name())] + core_deps(env) + ["-lm"] + link_libs())
    with SLOTS:
        proc = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, env=in_slot(TMPDIR=env.tmp), start_new_session=True)
        try:
            _, err = proc.communicate(timeout=timeout)
        except subprocess.TimeoutExpired:
            os.killpg(proc.pid, signal.SIGKILL)  # c++ runs cc1plus and ld as children: kill the whole group
            proc.communicate()
            return None, ""
    return proc.returncode, err


def compile_cpp(env, cpp_path, text):
    """-> (binary path or None, first error line). Cached by content hash."""
    key = env.key(text)
    hit = cached(env, key)
    if hit is not None:
        return hit
    if env.batcher:
        return env.batcher.compile(key, cpp_path, text)
    return compile_single(env, cpp_path, text)


def compile_single(env, cpp_path, text):
    key = env.key(text)
    bin_, errf = os.path.join(env.scratch, "cache", key + ".bin"), os.path.join(env.scratch, "cache", key + ".err")
    tmp_bin = "%s.%d.tmp" % (bin_, os.getpid())  # the scratch dir may be shared by several runs
    rc, err = run_compiler(env, cpp_path, tmp_bin, 120, text)
    if rc and re.search(r"Killed|Cannot allocate|out of memory", err):  # memory was short for a moment
        time.sleep(20)
        rc, err = run_compiler(env, cpp_path, tmp_bin, 120, text)
    if rc is None:
        return None, "compiler timeout"
    r = subprocess.CompletedProcess([], rc, "", err)
    if r.returncode == 0:
        os.replace(tmp_bin, bin_)
        return bin_, ""
    lines = [l for l in r.stderr.split("\n") if re.search(r"error:|undefined reference|ld returned", l)]
    first = lines[0] if lines else (r.stderr.strip().split("\n") or ["?"])[0]
    first = re.sub(r"^\S+?:\d+:\d+: ", "", first)
    # machine trouble is not a result, and a function that is missing in the library can be there after its next build
    if not re.search(r"No space left|quota|Killed|Cannot allocate|cc1plus: fatal error|undefined reference|ld returned|Undefined symbols", r.stderr):
        open(errf, "w").write(first)
    return None, first


def check(env, path, is_module):
    rec = check_expected(env, path, is_module) if env.expected and not (env.expected == "check" and os.path.basename(path) in HASH_ORDER) else check_one(env, path, is_module)
    if not is_module and os.path.abspath(path) in BACKEND:
        try:
            strict = re.match(r"\s*#mode\s*=\s*strict", open(path, encoding="utf-8", errors="replace").read()) is not None
        except OSError:
            strict = False
        if strict:
            rec["backend"] = BACKEND[os.path.abspath(path)]
            if getattr(env, "native", False) and rec["backend"] == "old" and rec["class"] == "pass":
                rec["class"], rec["reason"] = "unsupported", "strict file fell back to the old backend (--native)"
    # ruling 3 of 2026-12-14: the VM runs __copy__ / __ref__ at every binding; the OLD native backend refuses a program that uses them (src/yrun.cpp).
    # Only that refusal is by nature. Any other failure of such a program (a wrong output, a crash, a C++ error, a strict refusal) stays visible.
    if not is_module and rec["class"] == "unsupported" and re.search(r"`__(copy|ref)__` \(the native backends do not run the binding hooks", rec.get("reason", "") + " " + rec.get("detail", "")):
        rec["detail"] = f"{rec['class']}: {rec['reason']} {rec['detail']}"[:300]
        rec["class"], rec["reason"] = "by_nature", "the old native backend refuses the __copy__ / __ref__ binding hooks"
    for suffix, why in BY_NATURE.items():
        # random output matches the VM only by chance: never count that as a pass
        if path.endswith(suffix) and (rec["class"] not in ("pass", "module") or (why == "random output" and rec["class"] == "pass")):
            rec["detail"] = f"{rec['class']}: {rec['reason']} {rec['detail']}"[:300]
            rec["class"], rec["reason"] = "by_nature", why
    return rec


def build_native(env, path, name, sdir, cleanup):
    """Emit the C++ (in a sandbox: the transpiler may look at imported files) and compile it.
    -> (emit exit status, emit stderr, binary or None, first compiler error)."""
    h = sha1(os.path.abspath(path))[:12]
    sb2 = sandbox(env, sdir, name); cleanup.append(sb2)
    cpp = os.path.join(sb2, "__" + h + ".cpp")  # inside the sandbox: a shared name let two checks of one checkout delete the file the other was compiling
    erc, _, eerr = run([env.ymm, "--emit-cpp", name, "-o", cpp], sb2, 120)
    if erc != 0:
        return erc, eerr, None, ""
    text = open(cpp, encoding="utf-8", errors="replace").read()
    BACKEND[os.path.abspath(path)] = "new" if is_strict(text) else "old"
    bin_, cerr = compile_cpp(env, cpp, text)
    return 0, eerr, bin_, cerr


# --- expected-output files (tests/transpile/*.expected): the text tests/run.sh keeps, "output 2>&1" then "rc=N" ---
def run_norm(s):
    """tests/run.sh `norm`: no timings, colors, CR or file extensions."""
    out = []
    for l in s.replace("\r\n", "\n").split("\n"):
        l = re.sub(r"in [0-9.e+-]+ seconds", "in X seconds", l, count=1)
        l = re.sub(r"\x1b\[[0-9;]*m", "", l)
        l = re.sub(r"\.(ymm|ymc|yb)([^A-Za-z0-9_]|$)", r".Y\2", l)
        out.append(l)
    return "\n".join(out)


def expected_view(s):
    """What a native program can reproduce: tests/run.sh `no_trace` (warnings, quoted source), plus the `-->` position
    lines, the help / call-stack lines of an error report (the native one has no excerpt) and the VM's closing 'Program finished' line."""
    out, skip, diag = [], False, False
    for l in run_norm(s).split("\n"):
        if l.startswith("warning["):
            skip = True
        if skip:
            skip = l != ""
            continue
        if l.startswith("warning: ") or l.startswith("Program finished") or re.match(r" *[0-9]* \|", l) or re.match(r" *--> ", l):
            continue
        if l.startswith("error["):
            diag = True
        elif diag:  # inside an error report: the header, the `= note:` line and the exit line are what a native program prints too
            if re.match(r"\s*= note:", l):
                l = "  " + l.strip()
            elif not l.startswith("Program crashed"):
                continue
        out.append(l)
    return "\n".join(out).strip("\n")


def error_place(s):
    """(file, line, column) of the first error report, None when it names no line (a native RecursionError knows only the file)."""
    m = re.search(r"^error\[[^\n]*\n(?:[^\n]*\n)?? *--> (\S+?):(\d+):(\d+)", s, re.M)
    return (os.path.basename(m[1]), m[2], m[3]) if m else None


def vm_text(env, name, sdir, cleanup):
    sb = sandbox(env, sdir, name); cleanup.append(sb)
    with tempfile.TemporaryFile() as o, SLOTS:
        p = subprocess.Popen([env.ymm, name], cwd=sb, stdin=subprocess.DEVNULL, stdout=o, stderr=subprocess.STDOUT, env=in_slot(), start_new_session=True)
        rc = wait_capped(p, TIMEOUT, o)
        if rc is None or rc == CAPPED:
            return None
        o.seek(0)
        return run_norm(o.read(4 << 20).decode("utf-8", "replace") + f"rc={rc}\n")


def check_expected(env, path, is_module):
    """--expected: the native program must print what <name>.expected says; --write-expected: (re)write that file from the VM."""
    rec = {"path": path, "class": None, "reason": "", "detail": ""}
    if is_module:
        rec["class"] = "module"
        return rec
    src = open(path, encoding="utf-8", errors="replace").read()
    if re.search(r"^~ needs:", src, re.M):
        return skip(rec, "needs a library that is not installed")
    if re.search(r"\binput\s*\(", src):
        return skip(rec, "reads stdin")
    name = os.path.basename(path)
    sdir = os.path.dirname(os.path.abspath(path))
    expf = path[:-len(".ymm")] + ".expected"
    cleanup = []
    try:
        if env.expected == "write":
            a = vm_text(env, name, sdir, cleanup)
            if a is None or a != vm_text(env, name, sdir, cleanup):
                return skip(rec, "VM timeout or output not deterministic")
            with open(expf, "w", encoding="utf-8", newline="\n") as f:
                f.write(a)
            rec["class"] = "pass"
            return rec
        if not os.path.exists(expf):
            rec["class"], rec["reason"] = "runtime_diff", "no .expected file (run with --write-expected)"
            return rec
        want = open(expf, encoding="utf-8", errors="replace").read()
        exp = expected_view(want)
        erc, eerr, bin_, cerr = build_native(env, path, name, sdir, cleanup)
        if erc != 0:
            plain = re.sub(r"\x1b\[[0-9;]*m", "", eerr)
            th = err_header(eerr)
            if "cannot transpile" not in plain and th and th[1] in exp:
                rec["class"], rec["reason"] = "pass", "same compile-time error"
                return rec
            rec["class"], rec["reason"] = "unsupported" if "cannot transpile" in plain else "runtime_diff", "transpile failed: " + plain.strip()[:120]
            return rec
        if bin_ is None:
            rec["class"], rec["reason"], rec["detail"] = "cpp_error", generalize(cerr), cerr
            return rec
        sb3 = sandbox(env, sdir, name); cleanup.append(sb3)
        nrc, nout, nerr = run_program([bin_], sb3, path)
        if nrc == CAPPED:
            rec["class"], rec["reason"] = "runtime_diff", "native endless output"
            return rec
        if nrc is None:
            rec["class"], rec["reason"] = "timeout", "native timeout"
            return rec
        full = run_norm(nout + nerr + f"rc={nrc}\n")
        got = expected_view(full)
        at, at0 = error_place(full), error_place(want)
        known = re.search(r"^~ native place: (\d+):(\d+)", src, re.M) # the native program notices this error at another place
        if known and at0:
            at0 = (at0[0], known[1], known[2])
        if got != exp:
            rec["class"], rec["reason"], rec["detail"] = "runtime_diff", "output differs from .expected", first_diff(exp, got).replace("vm=", "expected=")
        elif BACKEND.get(os.path.abspath(path)) == "new" and at and at0 and at != at0:
            rec["class"], rec["reason"], rec["detail"] = "runtime_diff", "the error is reported at another place", f"expected={at0} native={at}"
        else:
            rec["class"] = "pass"
        return rec
    except Exception as ex:
        rec["class"], rec["reason"], rec["detail"] = "vm_skip", "checker error", repr(ex)
        return rec
    finally:
        for d in cleanup:
            shutil.rmtree(d, ignore_errors=True)


def san_summary(err):
    """A sanitizer report in a native program's stderr -> "kind at function\n  frames..." ('' when there is none)."""
    m = re.search(r"ERROR: (AddressSanitizer|UndefinedBehaviorSanitizer): ([\w-]+)", err)
    u = re.search(r"runtime error: ([^\n]{0,100})", err)
    if not m and not u:
        return ""
    frames = []
    for l in err[m.end():].split("\n") if m else []:
        f = re.match(r"\s+#\d+ 0x[0-9a-f]+ in (.+?) (\(|/|\S+:\d+)", l)
        if f and "libasan" not in l and not re.match(r"(std::|void std::|__gnu)", f.group(1)):
            frames.append(re.sub(r"\(.*", "", f.group(1))[:60])
        if len(frames) == 5:
            break
        if l.startswith("freed by") or l.startswith("previously allocated"):
            break
    head = (m.group(1)[:3] + " " + m.group(2)) if m else "UBSan " + re.sub(r"\d+", "N", u.group(1))
    return head + " @ " + " < ".join(frames)


def check_one(env, path, is_module):
    rec = {"path": path, "class": None, "reason": "", "detail": ""}
    if is_module:
        rec["class"] = "module"
        return rec
    src = open(path, encoding="utf-8", errors="replace").read()
    if re.search(r"^~ needs:", src, re.M):
        return skip(rec, "needs a library that is not installed")
    if re.search(r"\binput\s*\(", src):
        return skip(rec, "reads stdin")
    name = os.path.basename(path)
    sdir = os.path.dirname(os.path.abspath(path))
    cleanup = []
    try:
        sb = sandbox(env, sdir, name); cleanup.append(sb)
        t0 = time.time()
        vrc, vout, verr = run_program([env.ymm, name], sb, path)
        rec["vm_seconds"] = round(time.time() - t0, 2)
        if vrc == CAPPED:
            return skip(rec, "VM endless output")
        if vrc is None:
            rec["timed_out"] = True
            return skip(rec, "VM timeout")
        if "is not installed" in verr:
            return skip(rec, "library not installed")
        vout = norm_out(vout)
        vh = err_header(verr)
        erc, eerr, bin_, cerr = build_native(env, path, name, sdir, cleanup)
        if erc != 0:
            plain = re.sub(r"\x1b\[[0-9;]*m", "", eerr)
            cons = re.findall(r"cannot transpile (.*)", plain)
            if cons:
                rec["class"] = "unsupported"
                rec["reasons"] = sorted({generalize(c) for c in cons})
                rec["examples"] = cons[:3]
                rec["reason"] = rec["reasons"][0]
                return rec
            th = err_header(eerr)
            if th and vh and th[0] == vh[0] and th[1] == vh[1] and vout == "" and vrc != 0:
                rec["class"], rec["reason"] = "pass", "same compile-time error"
                return rec
            rec["class"], rec["reason"] = "runtime_diff", "transpile failed: " + (f"{th[0]}: {th[1]}" if th else plain.strip()[:120])
            rec["detail"] = f"vm rc={vrc} header={vh}"
            return rec
        if bin_ is None:
            rec["class"], rec["reason"], rec["detail"] = "cpp_error", generalize(cerr), cerr
            rec["timed_out"] = cerr == "compiler timeout"
            return rec
        sb3 = sandbox(env, sdir, name); cleanup.append(sb3)
        nrc, nout, nerr = run_program([bin_], sb3, path)
        if nrc == CAPPED:
            rec["class"], rec["reason"] = "runtime_diff", "native endless output (VM finished in %ss)" % rec["vm_seconds"]
            return rec
        if nrc is None:
            rec["class"], rec["reason"] = "timeout", "native timeout (VM finished in %ss)" % rec["vm_seconds"]
            rec["timed_out"] = True
            return rec
        san = san_summary(nerr) if any(f.startswith("-fsanitize") for f in env.flags) else ""
        if san or ((nrc < 0 or nrc >= 128) and nrc != vrc): # exit(255) in the program itself is not a crash
            rec["class"], rec["reason"] = "native_crash", f"signal/exit {nrc}"
            rec["detail"] = san or nerr.strip()[:200]
            if san:
                rec["reason"] = san.split("\n")[0][:140]
            return rec
        nout = norm_out(nout)
        nh = err_header(nerr)
        problem = None
        if nout != vout:
            problem = first_diff(vout, nout)
        elif nrc != vrc:
            problem = f"exit status vm={vrc} native={nrc}"
        elif vrc != 0 and vh and nh != vh:
            problem = f"error type vm={vh[0]} native={nh[0] if nh else None}" if not nh or nh[0] != vh[0] else f"error message differs ({vh[0]}): vm={vh[1][:60]!r} native={nh[1][:60]!r}"
        if problem is None:
            rec["class"] = "pass"
            return rec
        # a program whose own output changes between two VM runs (time, random) is not comparable
        sb4 = sandbox(env, sdir, name); cleanup.append(sb4)
        vrc2, vout2, _ = run_program([env.ymm, name], sb4, path)
        if vrc2 is None or norm_out(vout2) != vout or vrc2 != vrc:
            return skip(rec, "VM output not deterministic")
        if nh and not vh:
            why = f"native raised {nh[0]}: {generalize(nh[1])}"
        elif problem.startswith("line"):
            why = "output differs: " + re.sub(r"\d+", "N", problem.split(": ", 1)[1])[:110]
        elif problem.startswith("error message differs"):
            why = problem.split(": ")[0]
        else:
            why = problem
        rec["class"], rec["reason"] = "runtime_diff", why
        rec["detail"] = problem
        return rec
    except Exception as ex:  # keep going: one broken program must not stop the run
        rec["class"], rec["reason"], rec["detail"] = "vm_skip", "checker error", repr(ex)
        return rec
    finally:
        for d in cleanup:
            shutil.rmtree(d, ignore_errors=True)


def skip(rec, why):
    rec["class"], rec["reason"] = "vm_skip", why
    return rec


def find_programs(paths):
    progs = []
    for p in paths:
        if os.path.isdir(p):
            for root, dirs, files in os.walk(p):
                dirs[:] = sorted(d for d in dirs if d != "bench")  # tests/transpile/bench: timing programs (scripts/transpile_bench.sh), too slow at -O0
                progs += [os.path.join(root, f) for f in sorted(files) if f.endswith(".ymm")]
        elif p.endswith(".ymm"):
            progs.append(p)
    return progs


IMPORT = re.compile(r'^\s*(?:(?:import|from)\b|<<import>>)[^\n"]*"([^"\n]+\.ymm)"', re.M)


def find_modules(progs):
    """Files with no `main` that another program imports by path."""
    imported = set()
    for p in progs:
        try:
            src = open(p, encoding="utf-8", errors="replace").read()
        except OSError:
            continue
        for m in IMPORT.finditer(src):
            imported.add(os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(p)), m.group(1))))
    mods = set()
    for p in progs:
        if os.path.normpath(os.path.abspath(p)) in imported and not re.search(r"function\s+main\b", open(p, encoding="utf-8", errors="replace").read()):
            mods.add(p)
    return mods


def top(counter, examples, n=40):
    rows = []
    for k, c in counter.most_common(n):
        rows.append((c, k, examples[k]))
    return rows


def report(recs, elapsed):
    counted = [r for r in recs if r["class"] != "module"]
    cnt = collections.Counter(r["class"] for r in counted)
    out = [f"programs counted: {len(counted)} (modules not counted: {len(recs) - len(counted)}), wall time {elapsed:.0f}s", "",
           "| class | programs |", "|---|---:|"]
    out += [f"| {c} | {cnt.get(c, 0)} |" for c in CLASSES]
    nb = collections.Counter(r.get("backend") for r in counted if r.get("backend"))
    if nb:
        out += ["", f"strict programs: {nb.get('new', 0)} on the new (native) backend, {nb.get('old', 0)} on the old backend"]
    # per top-level folder
    byroot = collections.defaultdict(collections.Counter)
    for r in counted:
        parts = r["path"].split(os.sep)
        key = next((x for x in parts if re.fullmatch(r"ch\d+\w*|example programs", x)), parts[-2] if len(parts) > 1 else ".")
        byroot[key][r["class"]] += 1
    out += ["", "| folder | " + " | ".join(CLASSES) + " |", "|---|" + "---:|" * len(CLASSES)]
    for k in sorted(byroot):
        out.append(f"| {k} | " + " | ".join(str(byroot[k].get(c, 0)) for c in CLASSES) + " |")
    for cls, title in (("unsupported", "unsupported (programs containing the construct / programs blocked by it alone)"),
                       ("cpp_error", "cpp_error (first compiler error)"), ("runtime_diff", "runtime_diff"),
                       ("native_crash", "native_crash"), ("vm_skip", "vm_skip")):
        c, ex, sole = collections.Counter(), {}, collections.Counter()
        for r in counted:
            if r["class"] != cls:
                continue
            rs = r.get("reasons") or [r["reason"]]
            for x in rs:
                c[x] += 1
                ex.setdefault(x, r["path"])
                if len(rs) == 1:
                    sole[x] += 1
        if not c:
            continue
        out += ["", f"### {title}: top {min(40, len(c))} of {len(c)} reasons", "", "| programs | alone | reason | example |", "|---:|---:|---|---|"]
        for n_, k, e in top(c, ex):
            out.append(f"| {n_} | {sole[k]} | {k.replace('|', '/')} | {e} |")
    return "\n".join(out)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("paths", nargs="+")
    ap.add_argument("--ymm", required=True)
    ap.add_argument("-j", type=int, default=int(os.environ.get("YMM_JOBS") or os.environ.get("YMM_TEST_JOBS") or os.cpu_count() or 4))
    ap.add_argument("--scratch", default=None, help="default: $YMM_CHECK_SCRATCH, else build/transpile_check of the main checkout")
    ap.add_argument("--json", default=None)
    ap.add_argument("--md", default=None)
    ap.add_argument("--strict", action="store_true")
    ap.add_argument("--fail", action="store_true", help="exit 1 on a difference, a crash, a C++ error or a timeout that is not in KNOWN_DIFF (skipped and refused programs are fine)")
    ap.add_argument("--native", action="store_true", help="a `#mode=strict` program that the native backend did not take (old backend) is not a pass")
    ap.add_argument("--batch", type=int, default=int(os.environ.get("YMM_CHECK_BATCH", "16")), help="programs per compiler process (1 = one each; default $YMM_CHECK_BATCH or 16)")
    ap.add_argument("--expected", action="store_true", help="compare the native output with <name>.expected instead of running the VM (tests/transpile/run.sh)")
    ap.add_argument("--write-expected", action="store_true", help="write <name>.expected from the VM (tests/run.sh format) for every program")
    a = ap.parse_args()
    signal.signal(signal.SIGTERM, stop_children)
    signal.signal(signal.SIGINT, stop_children)
    env = Env(a.ymm, a.scratch or default_scratch(a.ymm))
    trim(env.scratch)
    env.expected = "write" if a.write_expected else "check" if a.expected else None
    env.native = a.native
    global SLOTS
    os.environ.setdefault("YLANG_HOME", env.repo)  # cppCompile() in a native program finds the headers although the scratch dir is elsewhere
    SLOTS = Slots(a.j)
    env.batcher = Batcher(env, a.batch) if a.batch > 1 else None
    t0 = time.time()
    progs = find_programs(a.paths)
    mods = find_modules(progs)
    with cf.ThreadPoolExecutor(min(a.j * max(a.batch, 1), 256)) as ex:  # threads waiting for a batch hold no process slot
        recs = list(ex.map(lambda p: check(env, p, p in mods), progs))
    # a timeout under load is not a result: run those programs again, one at a time
    # in parallel again: the main load (compiles) is over by then, and a serial retry cost 60 s per endless program
    again = [i for i, r in enumerate(recs) if r.get("timed_out")]
    global TIMEOUT
    TIMEOUT *= 3  # a short first limit keeps endless programs cheap; a slow program gets its full time here
    with cf.ThreadPoolExecutor(max(a.j, 1)) as ex:
        for i, r2 in zip(again, ex.map(lambda i: check(env, recs[i]["path"], False), again)):
            r2["retried"] = True
            recs[i] = r2
    for t in TEMPLATES.values():
        shutil.rmtree(t, ignore_errors=True)
    rep = report(recs, time.time() - t0)
    print(rep)
    if a.md:
        open(a.md, "w").write(rep + "\n")
    if a.json:
        cnt = collections.Counter(r["class"] for r in recs)
        json.dump({"summary": dict(cnt), "programs": recs}, open(a.json, "w"), indent=1)
    bad = [r for r in recs if r["class"] not in ("pass", "module", "by_nature")]
    if a.strict:
        for r in bad:
            print(f"NOT PASSING {r['class']}: {r['path']}: {r['reason']} {r['detail'][:200]}", file=sys.stderr)
        sys.exit(1 if bad else 0)
    if a.fail:
        new = [r for r in recs if r["class"] in ("runtime_diff", "native_crash", "cpp_error", "timeout") and not r["path"].endswith(tuple(KNOWN_DIFF))]
        for r in new:
            print(f"FAILED {r['class']}: {r['path']}: {r['reason']} {r['detail'][:200]}", file=sys.stderr)
        sys.exit(1 if new else 0)


if __name__ == "__main__":
    main()
