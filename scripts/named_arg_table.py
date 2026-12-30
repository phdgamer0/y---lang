#!/usr/bin/env python3
"""Prints the table of parameter names of every built-in function, method and module function (markdown).
Source: the rows of src/strict_sigs.cpp (kRows), the one list the VM, the checker and the linter read.
usage: scripts/named_arg_table.py > the table part of docs/named-arguments.md"""
import re, sys, os
here = os.path.dirname(os.path.abspath(__file__))
s = open(os.path.join(here, '..', 'src', 'strict_sigs.cpp')).read()
rows = ''.join(re.findall(r'R"ROWS\((.*?)\)ROWS"', s, re.S))
groups = {}
for l in rows.split('\n'):
    if not l or l.startswith('#'):
        continue
    m = re.match(r'(!?)([^(]*?)\.(\w+)\((.*)\) -> (.*)$', l)
    if not m or m.group(3).startswith('__'):
        continue
    scope = m.group(2) or 'function'
    groups.setdefault(scope, []).append(l.lstrip('!'))
for scope in sorted(groups, key=lambda k: (k != 'function', k.startswith('@'), k)):
    print(f'\n### {scope}\n\n```')
    for l in groups[scope]:
        print(re.sub(r'^[^(]*?\.(\w+\()', r'\1', l) if scope == 'function' else l)
    print('```')
