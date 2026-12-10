#!/usr/bin/env python3
"""Film strip of one ROM (Mac probe, bit-identical to the DSi): one picture
every <step> frames, 6 per row, to find where menus end and gameplay starts.
Usage: playfilm.py <rom name> [keys (DSi format; default: playkeys.tsv)] [from=60] [to=1800] [step=60] [out.png]"""
import sys, os, subprocess, tempfile
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import playkeys
from playcheck_png import png_read, png_write
n = os.path.basename(sys.argv[1])
spec = sys.argv[2] if len(sys.argv) > 2 and sys.argv[2] else playkeys.keys_for(n)
f0 = int(sys.argv[3]) if len(sys.argv) > 3 else 60
f1 = int(sys.argv[4]) if len(sys.argv) > 4 else 1800
step = int(sys.argv[5]) if len(sys.argv) > 5 else 60
out = sys.argv[6] if len(sys.argv) > 6 else 'device_logs/play/film.png'
fr = list(range(f0, f1 + 1, step))
d = tempfile.mkdtemp(dir='device_logs/play')
e = dict(os.environ, KEYS=playkeys.to_host(spec), SNAP=','.join(map(str, fr)), SNAPDIR=d)
subprocess.run(['src/tools/gbaprobe/gbaprobe', 'GBA_NDS_ROMS_FOR_TESTING/GBA/' + n, str(f1 + 1)], capture_output=True, env=e)
blank = (240, 160, [bytes(720)] * 160)
imgs = []
for f in fr:
    q = f'{d}/frame_{f:05d}.png'
    imgs.append(png_read(q) if os.path.exists(q) else blank)
    if os.path.exists(q): os.remove(q)
for q in os.listdir(d): os.remove(os.path.join(d, q))
os.rmdir(d)
H = os.environ.get('HALF') == '1'          # HALF=1: half-size pictures, 10 per row
if H: imgs = [(120, 80, [b''.join(r[x:x + 3] for x in range(0, 720, 6)) for r in im[2][::2]]) for im in imgs]; blank = (120, 80, [bytes(360)] * 80)
C = 10 if H else 6; PW = 120 if H else 240; PH = 80 if H else 160; rows = []; W = PW * C + 4 * (C - 1)
for r in range(0, len(imgs), C):
    g = imgs[r:r + C] + [blank] * (C - len(imgs[r:r + C]))
    for y in range(PH): rows.append((b'\xff\x00\xff' * 4).join(im[2][y] for im in g))
    rows += [b'\xff\xff\xff' * W] * 4
png_write(out, W, len(rows), rows)
print(f'{out}: frames {fr[0]}..{fr[-1]} step {step}, {C} per row; keys {spec}')
