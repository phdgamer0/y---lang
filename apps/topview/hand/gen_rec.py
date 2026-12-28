#!/usr/bin/env python3
"""Makes two recorded /proc copies for the heavy case of topview: gen_rec.py DIR [PROCESSES]  ->  DIR/rec1, DIR/rec2 (deterministic).
Each has PROCESSES (default 8000) folders `PID/stat` and a `meminfo`; rec2 is rec1 a few seconds later (more CPU ticks, some processes
gone, some new). The benchmark runs `topview between DIR/rec1 DIR/rec2 2 tree`."""
import os, random, shutil, sys

root = sys.argv[1]
n = int(sys.argv[2]) if len(sys.argv) > 2 else 8000
random.seed(20261229)
names = ["systemd", "kworker/0:1", "sshd", "bash", "python3", "node", "chrome (renderer)", "postgres: writer", "cron", "Xorg", "ydb shell", "compiler job"]
pids = sorted(random.sample(range(2, n * 4), n))
spec = {}
for i, pid in enumerate(pids):
    parent = 1 if i < 20 else random.choice(pids[max(0, i - 400):i])
    spec[pid] = (random.choice(names) + (f" {pid % 97}" if random.random() < 0.5 else ""), parent, "SSSSRDZ"[random.randrange(7)], random.randrange(0, 90000),
                 random.randrange(0, 40000), random.randrange(1, 40), random.randrange(100, 200000))
spec[1] = ("init", 0, "S", 5000, 2000, 1, 900)


def write(dst, tick_gain, drop, add):
    shutil.rmtree(dst, ignore_errors=True)
    os.makedirs(dst)
    for pid, (name, parent, state, ut, st, thr, pages) in spec.items():
        if drop and pid % 11 == 3:
            continue
        gain = random.Random(pid).randrange(0, tick_gain + 1) if tick_gain else 0
        os.makedirs(f"{dst}/{pid}")
        open(f"{dst}/{pid}/stat", "w").write(f"{pid} ({name}) {state} {parent} 0 0 0 0 0 0 0 0 0 {ut + gain} {st + gain // 3} 0 0 0 0 {thr} 0 0 0 {pages} 0 0\n")
    if add:
        for pid in range(n * 4 + 1, n * 4 + 1 + n // 10):
            os.makedirs(f"{dst}/{pid}")
            open(f"{dst}/{pid}/stat", "w").write(f"{pid} (new job {pid % 13}) R 1 0 0 0 0 0 0 0 0 0 10 5 0 0 0 0 2 0 0 0 5000 0 0\n")
    os.makedirs(f"{dst}/self")
    open(f"{dst}/meminfo", "w").write("MemTotal:       16384000 kB\nMemFree:         1000000 kB\nMemAvailable:    8000000 kB\n")


write(root + "/rec1", 0, False, False)
write(root + "/rec2", 400, True, True)
