#!/usr/bin/env python3
"""Find a bench key script: Mac probe run of one ROM with a DSi key spec,
screenshots at the given frames, one sheet (5 per row, frame numbers in the
file names). Usage: keyexplore.py <rom name> <key spec> <f1,f2,...> <out.png>"""
import sys, os, subprocess, tempfile
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import playkeys
from playcheck_png import png_read, png_write
n, spec, fr, out = sys.argv[1:5]
frames = [int(x) for x in fr.split(',')]
d = tempfile.mkdtemp(dir=os.path.dirname(os.path.abspath(out)))
e = dict(os.environ, KEYS=playkeys.to_host(spec) if spec != '-' else '', SNAP=fr, SNAPDIR=d)
subprocess.run(['src/tools/gbaprobe/gbaprobe', 'GBA_NDS_ROMS_FOR_TESTING/GBA/' + n, str(max(frames) + 1)], capture_output=True, env=e)
def pic(f):                                   # the per-line picture (line register writes applied) when the probe made one
    for q in (f'{d}/frame_{f:05d}_ln.png', f'{d}/frame_{f:05d}.png'):
        if os.path.exists(q): return png_read(q)
    return (240, 160, [bytes(720)] * 160)
ims = [pic(f) for f in frames]
C = 5; R = (len(ims) + C - 1) // C; rows = []
for r in range(R):
    for y in range(160):
        rows.append(b''.join((ims[r * C + c][2][y] if r * C + c < len(ims) else bytes(720)) + b'\xff\x00\xff' * 2 for c in range(C)))
png_write(out, C * 242, R * 160, rows)
print('frames:', ' '.join(map(str, frames)))
