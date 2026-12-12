#!/usr/bin/env python3
"""Contact sheet of DSi batch screenshots (fastbench SHOTS AUTO).

Usage: shotsheet.py <shots dir> <batch.tsv> <out.png>
  Tiles: the top screen at half size, 8 per row, in list order (b000.bmp ...).
  Also writes <out>.txt: tile number, ROM, colours in the picture (a blank or
  one-colour screen has few: a sign of a stuck or black scene).
"""
import sys, os, struct
sys.path.insert(0, os.path.dirname(__file__))
from playcheck_png import png_write

def bmp_read(p):                                    # 24-bit bottom-up BMP -> rows of RGB bytes
    d = open(p, 'rb').read()
    off = struct.unpack_from('<I', d, 10)[0]
    w, h = struct.unpack_from('<ii', d, 18)
    rs = (w * 3 + 3) & ~3
    rows = []
    for y in range(h):
        r = d[off + (h - 1 - y) * rs: off + (h - 1 - y) * rs + w * 3]
        rows.append(b''.join(r[x * 3:x * 3 + 3][::-1] for x in range(w)))
    return w, h, rows

d, tsv, out = sys.argv[1:4]
names = {}
for l in open(tsv):
    if l[:1].isdigit():
        r = l.rstrip('\n').split('\t'); names[int(r[0])] = os.path.basename(r[8])
idx = sorted(names) or sorted(int(f[1:4]) for f in os.listdir(d) if f.endswith('.bmp'))
TW, TH, COLS = 128, 96, 8
rowsn = (len(idx) + COLS - 1) // COLS
W, H = COLS * TW, rowsn * TH
img = [bytearray(W * 3) for _ in range(H)]
info = []
for k, i in enumerate(idx):
    p = os.path.join(d, f'b{i:03d}.bmp')
    if not os.path.exists(p) or os.path.getsize(p) < 54:     # missing, or cut off (v148k: 0-byte b035 after an SD hang)
        info.append(f'{k:3d} {names.get(i, "?")[:50]:50s} NO SHOT'); continue
    w, h, rows = bmp_read(p)
    cols = set()
    ox, oy = (k % COLS) * TW, (k // COLS) * TH
    for y in range(TH):
        src = rows[y * 2]
        for x in range(TW):
            px = src[x * 6:x * 6 + 3]
            cols.add(px)
            img[oy + y][(ox + x) * 3:(ox + x) * 3 + 3] = px
    info.append(f'{k:3d} {names.get(i, "?")[:50]:50s} colours={len(cols)}{"  FEW COLOURS" if len(cols) < 4 else ""}')
png_write(out, W, H, [bytes(r) for r in img])
open(out[:-4] + '.txt', 'w').write('\n'.join(info) + '\n')
print(f'sheet: {out} ({len(idx)} tiles)')
