#!/usr/bin/env python3
# Map release PC samples in ITCM (GBA_PCS_FINE, 64-byte buckets from 0x01000000)
# to the translator's memory stubs (GBA_STUBMAP offsets from base). Usage: stubprof.py TRAP.LOG
import sys, re
t = open(sys.argv[1], errors="replace").read().replace("\r", "")
m = re.search(r"GBA_STUBMAP base=([0-9a-f]+) (.*)", t)
base = int(m.group(1), 16)
segs = []
for k, v in re.findall(r"(\w+)=([0-9a-f/]+)", m.group(2)):
    for i, x in enumerate(v.split("/")):
        o = int(x, 16)
        if k == "tseg" or (o == 0 and k not in ("ld0",)): continue
        segs.append((base + o, f"{k}{i}" if "/" in v else k))
segs.sort()
b = {}
for l in re.findall(r"GBA_PCS_FINE (.*)", t):
    for e in l.split():
        o, n = e.split(":"); b[0x01000000 + int(o, 16)] = b.get(0x01000000 + int(o, 16), 0) + int(n)
tot = sum(re.findall(r"GBA_PCS itcm=(\d+) arena=(\d+) mainram=(\d+) other=(\d+)", t) and map(int, re.findall(r"GBA_PCS itcm=(\d+) arena=(\d+) mainram=(\d+) other=(\d+)", t)[0]))
acc = {}
for a, n in b.items():
    name = "(itcm code below stubs: C)" if a < base else "?"
    for s, k in segs:
        if a >= s: name = k
    acc[name] = acc.get(name, 0) + n
for k, n in sorted(acc.items(), key=lambda x: -x[1])[:12]:
    print(f"  {k:30s} {100 * n / tot:5.1f} %")
