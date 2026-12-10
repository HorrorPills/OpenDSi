#!/usr/bin/env python3
"""Gameplay check: is each ROM in real gameplay in the measured frames, or in
a menu, pause or selection screen? Mac probe (bit-identical to the DSi) with
the bench key script; screenshots at the given frames; contact sheets
(10 ROMs per sheet, one row per ROM) and a motion number per ROM.
Usage: playcheck.py [list=device_logs/library/prof_list.txt] [frames=1380,1500,1650,1800] [out=device_logs/play]
Keys: per ROM from device_logs/library/playkeys.tsv (name<TAB>key spec), else
the default bench keys (fastbench.sh K)."""
import sys, os, subprocess, hashlib
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from concurrent.futures import ThreadPoolExecutor
DEFK = 'START@300/90*36:4,A@330/45*72:4'
lst = sys.argv[1] if len(sys.argv) > 1 else 'device_logs/library/prof_list.txt'
FR = sys.argv[2] if len(sys.argv) > 2 and sys.argv[2] != 'auto' else ''   # default: per ROM S, S+120, S+270, S+420
out = sys.argv[3] if len(sys.argv) > 3 else 'device_logs/play'
os.makedirs(out, exist_ok=True)

from playcheck_png import png_read, png_write
import playkeys
T = playkeys.table()
roms = [l.rstrip('\n') for l in open(lst) if l.strip()]
def probe(n, keys, snaps, d, end):
    e = dict(os.environ, KEYS=keys, SNAP=','.join(map(str, snaps)), SNAPDIR=d)
    subprocess.run(['src/tools/gbaprobe/gbaprobe', 'GBA_NDS_ROMS_FOR_TESTING/GBA/' + n, str(end)], capture_output=True, env=e)
def img(q): return png_read(q) if os.path.exists(q) else (240, 160, [bytes(720)] * 160)
def diff(a, b): return sum(1 for y in range(0, 160, 2) for x in range(0, 720, 6) if a[2][y][x:x + 3] != b[2][y][x:x + 3]) / (80 * 120)
def one(p):
    n = os.path.basename(p); S = playkeys.start_for(n, T)
    frames = [int(x) for x in FR.split(',')] if FR else [S, S + 120, S + 270, S + 420]
    RT = frames[1] + 60; d = f'{out}/{hashlib.md5(n.encode()).hexdigest()[:10]}'
    os.makedirs(d + '/r1', exist_ok=True); os.makedirs(d + '/r2', exist_ok=True)
    spec = playkeys.keys_for(n, T); host = playkeys.to_host(spec)
    probe(n, host, frames, d, max(frames) + 1)
    imgs = [img(f'{d}/frame_{f:05d}.png') for f in frames]
    keep = ','.join(e for e in host.split(',') if not (int(e.split(':')[0]) < RT and int(e.split(':')[0]) + int(e.split(':')[2]) > RT - 60))
    probe(n, keep + f',{RT - 60}:RIGHT+UP:60', [RT], d + '/r1', RT + 1)
    probe(n, keep + f',{RT - 60}:LEFT+DOWN:60', [RT], d + '/r2', RT + 1)
    resp = diff(img(f'{d}/r1/frame_{RT:05d}.png'), img(f'{d}/r2/frame_{RT:05d}.png'))
    mot = [diff(imgs[i], imgs[i + 1]) for i in range(len(imgs) - 1)]
    return n, imgs, mot, n in T, resp
res = list(ThreadPoolExecutor(8).map(one, roms))
for s in range(0, len(res), 10):
    grp = res[s:s + 10]; W = 240 * 4 + 12; rows = []
    for n, imgs, mot, own, resp in grp:
        for y in range(160): rows.append((b'\xff\x00\xff' * 4).join(im[2][y] for im in imgs))
        rows += [b'\xff\xff\xff' * W] * 4
    png_write(f'{out}/sheet_{s // 10}.png', W, len(rows), rows)
print('motion: share of pixels changed between the shown frames; resp: frame 1560 after RIGHT+UP vs LEFT+DOWN from 1500')
print('(resp near 0: the game ignores the D-pad = menu text, cutscene, pause or a still screen)')
for i, (n, imgs, mot, own, resp) in enumerate(res):
    print(f'{i // 10}.{i % 10}  resp {resp:4.2f}  mot ' + ' '.join(f'{m:4.2f}' for m in mot) + f'  {"own " if own else "def "}{n}')
