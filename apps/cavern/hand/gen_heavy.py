#!/usr/bin/env python3
"""Makes the heavy case of cavern: gen_heavy.py  ->  heavy_world.txt, heavy.txt (deterministic).
A ring of three rooms with 1200 things each (the player starts in `cellar`), no foes. The script takes, drops, uses and lists things and
walks around; it never uses a weapon, armour or the lamp after dropping it (a dropped thing is const on the VM). Run:
  cavern heavy_world.txt < heavy.txt"""
import random
r = random.Random(4242)
rooms = ["cellar", "hall", "vault"]
names = {}
out = []
for ri, room in enumerate(rooms):
    out += [f"room {room} The {room.title()}", f"  A big room, number {ri}.", f"  exit north {rooms[(ri + 1) % 3]}", f"  exit south {rooms[ri - 1]}"]
    items = []
    for i in range(1200):
        k = r.choice(["f", "f", "t", "t", "k", "g", "a"])
        n = f"{k}{ri}x{i}"
        kind = {"f": f"food {r.randint(1, 9)}", "t": f"treasure {r.randint(1, 50)}", "k": f"key door{r.randint(1, 3)}", "g": f"weapon {r.randint(1, 5)}", "a": f"armour {r.randint(1, 3)}"}[k]
        out.append(f"  item {n} A thing called {n}, number {i}. | {kind}")
        items.append(n)
    if ri == 0:
        out.append("  item lamp A brass oil lamp. | light")
    names[room] = items
    out.append("")
open("heavy_world.txt", "w").write("\n".join(out))
allnames = [n for v in names.values() for n in v]
cmds = ["take lamp", "use lamp"]
for i in range(45000):
    x = r.random()
    n = r.choice(allnames)
    if x < 0.30: cmds.append(f"take {n}")
    elif x < 0.50: cmds.append(f"drop {n}" if n[0] in "ftk" else f"use {n}")
    elif x < 0.65: cmds.append(f"use {n}")
    elif x < 0.72: cmds.append(r.choice(["go north", "go south"]))
    elif x < 0.74: cmds.append("look")
    elif x < 0.7405: cmds.append("take all")
    elif x < 0.75: cmds.append("use lamp")
    elif x < 0.7503: cmds.append("bag")
    else: cmds.append(f"take {n}")
open("heavy.txt", "w").write("\n".join(cmds) + "\n")
