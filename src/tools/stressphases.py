#!/usr/bin/env python3
"""Per-phase fps of the stress ROM (8 phases x 600 frames) from a TRAP.LOG.
Usage: stressphases.py TRAP.LOG label"""
import re,sys
L=open(sys.argv[1],"rb").read().decode("latin1").splitlines()
s=max(i for i,l in enumerate(L) if "GBA_RUN_BEGIN" in l); L=L[s:]
d={int(re.search(r"frame=(\d+)",l).group(1)):int(re.search(r"real_ms=(\d+)",l).group(1)) for l in L if "GBA_FRAME" in l}
names=["logic","mixer","smc-mixer","calls","hbl-irq","dma","flash","all"]
out=[]
for p in range(8):
    a,b=p*600+60,p*600+600
    if a in d and b in d: out.append(f"{names[p]}={540*1000/(d[b]-d[a]):.1f}")
print(sys.argv[2], " ".join(out))
