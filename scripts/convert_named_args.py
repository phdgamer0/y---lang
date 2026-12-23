#!/usr/bin/env python3
"""Rewrites the bare named arguments of user functions (`f(a = 1)`) to the `%` form (`f(%a = 1)`) in .ymm files.
It uses the parser's own positions: it runs `ymm fix --only=bare-named-argument` (lint W0051, which carries the exact line and column of each
name), never a regular expression.
usage: scripts/convert_named_args.py [--ymm path/to/ymm] [--keep name ...] FILE_OR_DIR...
  --keep NAME   leave the file(s) whose path contains NAME alone (tests of the old form)"""
import os, subprocess, sys

def main(argv):
    ymm = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'build', 'release', 'ymm')
    keep, paths = [], []
    i = 0
    while i < len(argv):
        if argv[i] == '--ymm': ymm = argv[i + 1]; i += 2
        elif argv[i] == '--keep': keep.append(argv[i + 1]); i += 2
        else: paths.append(argv[i]); i += 1
    files = []
    for p in paths:
        if os.path.isdir(p):
            for d, _, fs in os.walk(p):
                files += [os.path.join(d, f) for f in fs if f.endswith('.ymm')]
        else:
            files.append(p)
    changed = 0
    for f in sorted(files):
        if any(k in f for k in keep): continue
        r = subprocess.run([ymm, 'fix', '--only=bare-named-argument', f], capture_output=True, text=True, timeout=60)
        if 'applied' in r.stdout and 'applied 0' not in r.stdout:
            changed += 1
            print(r.stdout.strip().splitlines()[-1], f)
    print(f'{changed} files converted')

if __name__ == '__main__':
    main(sys.argv[1:])
