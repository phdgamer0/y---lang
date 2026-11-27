#!/usr/bin/env python3
"""Mutation fuzzer for .ymc/.yb loading. usage: fuzz_compiled.py ymm N seed test.ymm... ; exit 1 on any crash (rc>=128)."""
import random, subprocess, sys, os, tempfile, re, shutil
ymm, total, seed = os.path.abspath(sys.argv[1]), int(sys.argv[2]), int(sys.argv[3])
tests = [os.path.abspath(t) for t in sys.argv[4:]]
rnd = random.Random(seed)
d = tempfile.mkdtemp()
def mutate_bin(b):
    b = bytearray(b); k = rnd.randrange(6)
    if k == 0 or not b:
        if b: b[rnd.randrange(len(b))] ^= 1 << rnd.randrange(8)
    elif k == 1:
        for _ in range(rnd.randint(2, 8)): b[rnd.randrange(len(b))] = rnd.randrange(256)
    elif k == 2: b = b[:rnd.randrange(len(b))]
    elif k == 3:
        a = rnd.randrange(len(b)); n = rnd.randint(1, 16); c = rnd.randrange(len(b)); b[a:a] = b[c:c + n]
    elif k == 4:
        a = rnd.randrange(len(b)); del b[a:a + rnd.randint(1, 8)]
    else: b[rnd.randrange(len(b))] = rnd.choice([0, 1, 255, 127, 128])
    return bytes(b)
def mutate_yb(s):
    toks = re.split(r'(\s+)', s.decode('latin1')); idx = [i for i, t in enumerate(toks) if t.strip()]
    for _ in range(rnd.randint(1, 3)):
        i = rnd.choice(idx)
        r = rnd.randrange(4)
        if r == 0: toks[i] = str(rnd.choice([0, 1, 2, 255, 256, 65535, 99999, -1, 2**31, 2**63]))
        elif r == 1: toks[i] = rnd.choice(idx and [toks[j] for j in idx])
        elif r == 2: toks[i] = ''
        else: toks[i] = toks[i] + str(rnd.randrange(10))
    return ''.join(toks).encode('latin1')
srcs = []
for t in tests:
    name = os.path.basename(t)[:-4]; w = os.path.join(d, name); os.makedirs(w); shutil.copy(t, w)
    for fl, ext in (([], 'ymc'), (['-h'], 'yb')):
        subprocess.run([ymm, '-c'] + fl + [name + '.ymm'], cwd=w, capture_output=True)
        f = os.path.join(w, name + '.' + ext)
        if os.path.exists(f): srcs.append((f, ext, open(f, 'rb').read()))
crashes = 0; ok = 0; err = 0; to = 0
for n in range(total):
    f, ext, data = srcs[n % len(srcs)]
    m = (mutate_bin if ext == 'ymc' else mutate_yb)(data)
    p = os.path.join(os.path.dirname(f), 'mut.' + ext); open(p, 'wb').write(m)
    try:
        r = subprocess.run([ymm, p], capture_output=True, timeout=5, stdin=subprocess.DEVNULL, cwd=os.path.dirname(f))
        rc = r.returncode
    except subprocess.TimeoutExpired: to += 1; continue
    if rc < 0 or rc >= 128:
        crashes += 1; keep = f'{d}/crash{crashes}.{ext}'; shutil.copy(p, keep); print('CRASH rc', rc, keep, flush=True)
    elif rc == 0: ok += 1
    else: err += 1
print(f'runs={total} ok={ok} clean_err={err} timeout={to} crashes={crashes}')
sys.exit(1 if crashes else 0)
