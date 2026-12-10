#!/usr/bin/env python3
"""Search bench key scripts that reach real gameplay (Mac probe, bit-identical
to the DSi). Per ROM: menu-phase candidates x gameplay-phase candidates; score =
D-pad response at frame RT (RIGHT+UP vs LEFT+DOWN held from RT-60) + motion
in 1500..1800. Writes the best per ROM to <out> (name, keys, score); check the
pictures (playcheck.py) before adding a row to playkeys.tsv.
Usage: playsearch.py [list] [out=device_logs/play/search.tsv] [names filter substring]"""
import sys, os, subprocess, tempfile, shutil
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from concurrent.futures import ProcessPoolExecutor
from playcheck_png import png_read
import playkeys
lst = sys.argv[1] if len(sys.argv) > 1 and sys.argv[1] else 'device_logs/library/prof_list.txt'
out = sys.argv[2] if len(sys.argv) > 2 else 'device_logs/play/search.tsv'
flt = sys.argv[3] if len(sys.argv) > 3 else ''
def rep(btn, first, per, ln, end):
    n = max(1, (end - first) // per); return f'{btn}@{first}/{per}*{n}:{ln}'
def MENU(S):
    E = S - 200
    return {
        'm1': rep('START', 200, 120, 4, E) + ',' + rep('A', 260, 60, 4, E),
        'm2': rep('A', 150, 30, 4, E),
        'm3': rep('START', 150, 40, 4, E),
        'm4': rep('START', 150, 80, 4, E) + ',' + rep('A', 190, 80, 4, E),
        'm5': 'START@150/60*6:4,' + rep('A', 500, 20, 4, E),
        'm6': rep('A', 150, 15, 3, E),
        'm7': rep('START', 200, 30, 4, E - 100) + f',A@{E - 60}:4',
        'm8': rep('START', 150, 60, 4, E) + ',' + rep('A', 180, 60, 4, E) + f',B@{E + 10}:4',
        'm9': rep('A', 100, 45, 4, (S + 100) // 2) + ',' + rep('START', (S + 100) // 2, 45, 4, E),
        'mA': rep('START', 150, 60, 4, E) + ',' + rep('A', 170, 60, 4, E) + ',' + rep('DOWN', 190, 240, 4, E),
        'mB': rep('B', 150, 30, 4, E) + ',' + rep('START', 165, 60, 4, E),
    }
import random
def RANDMENU(S, seed):
    """NRAND=n: n random menu phases (periodic presses of random buttons), deterministic per seed."""
    r = random.Random(seed); E = S - 200; parts = []
    for _ in range(r.randint(3, 6)):
        b = r.choices(['A', 'START', 'DOWN', 'RIGHT', 'B', 'UP', 'LEFT'], [40, 15, 15, 10, 8, 6, 6])[0]
        f = r.randint(100, max(101, S // 2)); per = r.choice([20, 30, 45, 60, 90, 120, 200])
        parts.append(rep(b, f, per, 4, E))
    return ','.join(parts)
def PLAY(S):
    G = S - 180; E = S + 480
    return {
        'p1': rep('RIGHT', G, 90, 60, E) + ',' + rep('A', G, 20, 8, E) + ',' + rep('B', G + 10, 45, 4, E) + ',' + rep('UP', G + 50, 180, 20, E),
        'p2': f'A@{G}:{E - G},' + rep('RIGHT', G + 100, 120, 30, E) + ',' + rep('LEFT', G + 160, 120, 30, E),
    }
def img(q): return png_read(q) if os.path.exists(q) else None
def diff(a, b):
    if not a or not b: return 0.0
    return sum(1 for y in range(0, 160, 2) for x in range(0, 720, 6) if a[2][y][x:x + 3] != b[2][y][x:x + 3]) / (80 * 120)
def probe(n, keys, snaps, d, end):
    e = dict(os.environ, KEYS=keys, SNAP=','.join(map(str, snaps)), SNAPDIR=d)
    subprocess.run(['src/tools/gbaprobe/gbaprobe', 'GBA_NDS_ROMS_FOR_TESTING/GBA/' + n, str(end)], capture_output=True, env=e)
def score(n, spec, S):
    RT = S + 180
    d = tempfile.mkdtemp(dir='device_logs/play')
    try:
        host = playkeys.to_host(spec)
        W = [S + 120, S + 270, S + 420]
        probe(n, host, W, d, S + 421)
        im = [img(f'{d}/frame_{f:05d}.png') for f in W]
        keep = ','.join(e for e in host.split(',') if not (int(e.split(':')[0]) < RT and int(e.split(':')[0]) + int(e.split(':')[2]) > RT - 60))
        os.makedirs(d + '/a'); os.makedirs(d + '/b')
        probe(n, keep + f',{RT - 60}:RIGHT+UP:60', [RT], d + '/a', RT + 1)
        probe(n, keep + f',{RT - 60}:LEFT+DOWN:60', [RT], d + '/b', RT + 1)
        resp = diff(img(f'{d}/a/frame_{RT:05d}.png'), img(f'{d}/b/frame_{RT:05d}.png'))
        mot = (diff(im[0], im[1]) + diff(im[1], im[2])) / 2
        return resp, mot
    finally:
        shutil.rmtree(d, ignore_errors=True)
roms = [os.path.basename(l.rstrip('\n')) for l in open(lst) if l.strip() and flt in l]
SS = [int(x) for x in os.environ.get('STARTS', '1380,2400,3600').split(',')]
NR = int(os.environ.get('NRAND', '0'))
MK = (lambda S: {f'r{i:02d}': RANDMENU(S, i) for i in range(NR)}) if NR else MENU
jobs = [(n, mk, pk, S) for S in SS for n in roms for mk in MK(S) for pk in PLAY(S)]
def run(j):
    n, mk, pk, S = j; spec = MK(S)[mk] + ',' + PLAY(S)[pk]
    assert len(spec) < 256, spec
    r, m = score(n, spec, S); return n, mk + str(S), pk, spec, r, m
res = []
if __name__ == '__main__':
    with ProcessPoolExecutor(os.cpu_count() or 8) as ex, open(out + '.part', 'a') as pf:   # processes: the PNG decode is pure Python
        for x in ex.map(run, jobs, chunksize=4):
            res.append(x); pf.write('\t'.join(map(str, x)) + '\n'); pf.flush()
if __name__ == '__main__':
    best = {}
    for n, mk, pk, spec, r, m in res:
        s = r + 0.2 * m
        if n not in best or s > best[n][0]: best[n] = (s, mk, pk, spec, r, m)
    with open(out, 'w') as f:
        for n in roms:
            s, mk, pk, spec, r, m = best[n]
            f.write(f'{n}\t{spec}\t{mk[3:] if NR else mk[2:]}\t{s:.2f}\n')
            allr = ' '.join(f'{x[1][:3]}{x[2][1]}@{x[1][3:]}:{x[4]:.2f}' for x in res if x[0] == n and x[4] >= 0.3)
            print(f'{s:4.2f} resp {r:4.2f} mot {m:4.2f} {mk}+{pk}  {n[:40]}\n      {allr}')
