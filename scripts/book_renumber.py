#!/usr/bin/env python3
"""Renumber the book chapters in the strict-example bookkeeping (owner ruling 2026-12-19: the standard library became chapter 14).

old chapter 13 stdlib examples -> book/ch14/ (the files listed in MOVED), old ch14 -> ch15, old ch15 -> ch16.
Applies to: strict_examples/{MANIFEST.tsv,OVERRIDES.tsv,HAND.txt}, the folders strict_examples/book/chNN, and the `chNN/name` paths in
docs/native-gap.md, scripts/*.py|sh and tests/transpile/*.ymm. Run it ONCE on a tree that still has the OLD paths (for example a branch
that was cut before the renumbering, before it is merged); a marker file strict_examples/.book_renumbered stops a second run
(--force to override). Rows of the four deleted dynamic-by-purpose examples (DROPPED) are removed.
usage: scripts/book_renumber.py [REPO_DIR] [--force] [--dry]"""
import os, re, shutil, sys
MOVED = {'convert_big.ymm': 'convert_big.ymm', 'math_argcount.ymm': 'math_argcount.ymm', 'math_base_errors.ymm': 'math_base_errors.ymm', 'math_base.ymm': 'math_base.ymm', 'math_basic.ymm': 'math_basic.ymm', 'math_big.ymm': 'math_big.ymm', 'math_constants.ymm': 'math_constants.ymm', 'math_domain.ymm': 'math_domain.ymm', 'math_maprange.ymm': 'math_maprange.ymm', 'math_number_errors.ymm': 'math_number_errors.ymm', 'math_numbers.ymm': 'math_numbers.ymm', 'math_pi_full.ymm': 'math_pi_full.ymm', 'math_radians.ymm': 'math_radians.ymm', 'math_round.ymm': 'math_round.ymm', 'math_sqrt_neg.ymm': 'math_sqrt_neg.ymm', 'math_stats.ymm': 'math_stats.ymm', 'math_string.ymm': 'math_string.ymm', 'math_triangle.ymm': 'math_triangle.ymm', 'math_trig.ymm': 'math_trig.ymm', 'random_deck.ymm': 'random_deck.ymm', 'random_dice.ymm': 'random_dice.ymm', 'random_range.ymm': 'random_range.ymm', 'random_tour.ymm': 'random_tour.ymm', 'time_clock.ymm': 'time_clock.ymm', 'time_format.ymm': 'time_format.ymm', 'time_fraction.ymm': 'time_fraction.ymm', 'time_lenient.ymm': 'time_lenient.ymm', 'time_local.ymm': 'time_local.ymm', 'time_now_length.ymm': 'time_now_length.ymm', 'regex_clean.ymm': 'regex_clean.ymm', 'regex_contacts.ymm': 'regex_contacts.ymm', 'regex_file.ymm': 'regex_file.ymm', 'regex_tour.ymm': 'regex_tour.ymm', 'regex_validate.ymm': 'regex_validate.ymm', 'vector_build.ymm': 'vector_build.ymm', 'vector_literal.ymm': 'vector_literal.ymm', 'vector_whole.ymm': 'vector_whole.ymm', 'system_args_star.ymm': 'system_args_star.ymm', 'system_args.ymm': 'system_args.ymm', 'system_basics.ymm': 'system_basics.ymm', 'system_beep.ymm': 'system_beep.ymm', 'system_color.ymm': 'system_color.ymm', 'system_exit.ymm': 'system_exit.ymm', 'os_files.ymm': 'os_files.ymm', 'os_shell.ymm': 'os_shell.ymm', 'os_env.ymm': 'os_env.ymm', 'os_filesize_missing.ymm': 'os_filesize_missing.ymm', 'os_errors.ymm': 'os_errors_more.ymm', 'fs1.ymm': 'fs1.ymm', 'fs2.ymm': 'fs2.ymm', 'fs_append.ymm': 'fs_append.ymm', 'fs_closed.ymm': 'fs_closed.ymm', 'fs_existing.ymm': 'fs_existing.ymm', 'fs_flags_perm.ymm': 'fs_flags_perm.ymm', 'fs_methods.ymm': 'fs_methods.ymm', 'fs_new.ymm': 'fs_new.ymm', 'fs_safeopen.ymm': 'fs_safeopen.ymm', 'fs_truncate.ymm': 'fs_truncate.ymm', 'fs_types.ymm': 'fs_types.ymm', 'bytes_file.ymm': 'bytes_file.ymm', 'bytes_literal.ymm': 'bytes_literal.ymm', 'ffi_errors.ymm': 'ffi_errors.ymm', 'ffi_lists.ymm': 'ffi_lists.ymm', 'ffi_sum.ymm': 'ffi_sum.ymm', 'events_args.ymm': 'events_args.ymm', 'events_import.ymm': 'events_import.ymm', 'o_Events.ymm': 'o_Events.ymm', 'o_FFI.ymm': 'o_FFI.ymm', 'o_Serial.ymm': 'o_Serial.ymm', 'o_Socket.ymm': 'o_Socket.ymm', 'serial_fail.ymm': 'serial_fail.ymm', 'socket_missing.ymm': 'socket_missing.ymm', 'logbook.ymm': 'logbook.ymm', 'logtools.ymm': 'logtools.ymm'}
DROPPED = ['random_errors.ymm', 'regex_errors.ymm', 'vector_error.ymm', 'vector_more.ymm']
args = [a for a in sys.argv[1:] if not a.startswith("--")]
repo = os.path.abspath(args[0] if args else os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
dry, force = "--dry" in sys.argv, "--force" in sys.argv
SE = os.path.join(repo, "strict_examples")
marker = os.path.join(SE, ".book_renumbered")
if os.path.exists(marker) and not force:
    sys.exit("already renumbered (%s exists)" % marker)

def fin(path):
    m = re.match(r"book/ch(\d\d)/(.*)", path)
    if not m:
        return path
    c, rest = m.groups()
    if c == "13" and rest in MOVED:
        return "book/ch14/" + MOVED[rest]
    return {"14": "book/ch15/", "15": "book/ch16/"}.get(c, "book/ch%s/" % c) + rest if c in ("14", "15") else path

def rd(p): return open(p, "rb").read().decode("utf-8", "surrogateescape")
def wr(p, s):
    if not dry: open(p, "wb").write(s.encode("utf-8", "surrogateescape"))

# 1. folders: moved files first (ch13 -> ch14 stage name ch99), then ch15 -> ch16, ch14 -> ch15, stage -> ch14
B = os.path.join(SE, "book")
if os.path.isdir(B) and not dry:
    stage = os.path.join(B, "ch99"); os.makedirs(stage, exist_ok=True)
    for old, new in MOVED.items():
        s = os.path.join(B, "ch13", old)
        if os.path.exists(s): shutil.move(s, os.path.join(stage, new))
    for a, b in (("ch15", "ch16"), ("ch14", "ch15")):
        if os.path.isdir(os.path.join(B, a)):
            if os.path.exists(os.path.join(B, b)): sys.exit("%s exists" % b)
            os.rename(os.path.join(B, a), os.path.join(B, b))
    if os.path.isdir(os.path.join(B, "ch14")): sys.exit("ch14 exists")
    os.rename(stage, os.path.join(B, "ch14"))
# 2. tables
for f in ("MANIFEST.tsv", "OVERRIDES.tsv", "HAND.txt"):
    p = os.path.join(SE, f)
    if not os.path.exists(p): continue
    L = rd(p).split("\n"); out = []; n = 0
    for l in L:
        c = l.split("\t")
        if c[0].startswith("book/ch13/") and c[0][len("book/ch13/"):] in DROPPED: n += 1; continue
        c[0] = fin(c[0]); out.append("\t".join(c))
    if f == "MANIFEST.tsv":
        head, rows, tail = out[0], [l for l in out[1:] if l], ""
        out = [head] + sorted(rows, key=lambda l: l.split("\t")[0]) + [""]
    wr(p, "\n".join(out)); print(f, "dropped", n)
# 3. chNN/name paths in docs and scripts
def rep(m):
    c, rest = m.group(1), m.group(2)
    if c == "13":
        key = rest if rest.endswith(".ymm") else rest + ".ymm"
        if key in MOVED:
            nn = MOVED[key]
            return "ch14/" + (nn if rest.endswith(".ymm") else nn[:-4])
        return m.group(0)
    return {"14": "ch15/", "15": "ch16/"}[c] + rest
targets = [os.path.join(repo, "docs", "native-gap.md")]
for d in ("scripts", os.path.join("tests", "transpile")):
    dd = os.path.join(repo, d)
    if os.path.isdir(dd):
        targets += [os.path.join(dd, f) for f in os.listdir(dd) if f.endswith((".py", ".sh", ".ymm")) and f != "book_renumber.py"]
for p in targets:
    if not os.path.isfile(p): continue
    s = rd(p); t = re.sub(r"(?<![\w/])ch(13|14|15)/([\w][\w/.\-]*)", rep, s)
    if t != s: wr(p, t); print("paths in", os.path.relpath(p, repo))
if not dry: open(marker, "w").write("")
