#!/usr/bin/env python3
# Cycle-aligned replay of native runs. Inputs: Mac trace (lines "pc op cycle"
# or "pc cycle") and the DSi TRACEW log (k=5 start cycle, k=3 n/x per run).
# Finds, per native run, the Mac instruction at the same pc nearest to the
# DSi start cycle; reports the first run whose offset differs from the one
# before (the run before it, or what ran between them, is wrong), and runs
# whose own cycles differ. Usage: xlreplay.py mac_trace dsi_trc
import sys,re
H=[]
for l in open(sys.argv[1]):
    f=l.split()
    if len(f)==3 and re.match(r'^[0-9a-f]{8}$',f[0]) and f[2].isdigit(): H.append((int(f[0],16),int(f[2]),f[1]))
    elif len(f)==2 and re.match(r'^[0-9a-f]{8}$',f[0]) and f[1].isdigit(): H.append((int(f[0],16),int(f[1]),''))
occ={}
for i,(p,c,o) in enumerate(H): occ.setdefault(p,[]).append((c,i))
runs=[]; start=None
for l in open(sys.argv[2]):
    m=re.search(r'k=5 a=([0-9a-f]+) b=(\d+)',l)
    if m: start=(int(m.group(1),16)&~1,int(m.group(2))); continue
    m=re.search(r'k=3 a=([0-9a-f]+) b=(\d+) c=(\d+)',l)
    if m and start: runs.append((start[0],start[1],int(m.group(2)),int(m.group(3))))
prev=None; shown=0
for k,(pc,c,n,x) in enumerate(runs):
    cand=occ.get(pc,[])
    if not cand: continue
    hc,j=min(cand,key=lambda t:abs(t[0]-(c+(prev or 0))))
    off=hc-c
    own = H[j+n][1]-H[j][1] if j+n < len(H) else None
    if prev is not None and off!=prev and shown<4:
        shown+=1
        pr=runs[k-1]
        print(f"offset {prev} -> {off} at run {k} pc={pc:08x}; previous run pc={pr[0]:08x} n={pr[2]} native={pr[2]+pr[3]}")
    if own is not None and own!=n+x and shown<8:
        shown+=1
        print(f"run {k} pc={pc:08x} n={n} native={n+x} mac={own}")
        print('   ',' '.join(f"{H[i][0]&0xffffff:06x}:{H[i+1][1]-H[i][1]}" for i in range(j,min(j+n+1,j+48))))
    prev=off
print("runs",len(runs))
