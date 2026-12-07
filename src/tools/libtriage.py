#!/usr/bin/env python3
# Library triage on the Mac reference core (gbaprobe): every .gba in a folder,
# N frames with the new-games keys, in parallel. One TSV line per ROM:
# verdict, stop reason, first visible frame, save type, size, game code, CRC.
# Usage: src/tools/libtriage.py <folder> [frames=1800] [out.tsv]
# Verdicts: ok (frame limit, picture on), blank (frame limit, no picture yet),
# stop:<reason> (the core stopped: undefined opcode, unknown BIOS call, bad pc,
# halt forever), timeout (> 60 s), error (no PROBE_END).
import os, re, subprocess, sys
from concurrent.futures import ThreadPoolExecutor

os.chdir(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..'))
folder = sys.argv[1]
frames = sys.argv[2] if len(sys.argv) > 2 else '1800'
out = sys.argv[3] if len(sys.argv) > 3 else 'device_logs/library/gba_triage.tsv'
keys = subprocess.run(['python3', 'src/tools/keys2host.py', 'START@300/90*36:4,A@330/45*72:4'],
                      capture_output=True, text=True).stdout.strip()
roms = sorted(f for f in os.listdir(folder) if f.lower().endswith('.gba') and not f.startswith('.'))

def one(name):
    path = os.path.join(folder, name)
    try:
        r = subprocess.run(['src/tools/gbaprobe/gbaprobe', path, frames], capture_output=True,
                           text=True, errors='replace', timeout=60, env=dict(os.environ, KEYS=keys))
    except subprocess.TimeoutExpired:
        return [name, 'timeout', '', '', '', '', '', '']
    o = r.stdout
    end = re.search(r'PROBE_END stop=(\S+) pc=(\S+) opcode=(\S+).*?first_display_frame=(\d+)', o)
    save = re.search(r'SAVE_TYPE tag=(\S+)', o)
    beg = re.search(r'size=(\d+) title=.* code=(\S*)', o)
    crc = re.search(r'STATE_HASH crc=(\S+)', o)
    if not end:
        return [name, 'error', '', '', save.group(1) if save else '', beg.group(1) if beg else '', '', '']
    stop, pc, opc, fd = end.groups()
    if stop == 'frame_limit':
        verdict = 'ok' if int(fd) else 'blank'
    else:
        verdict = 'stop:' + stop
    return [name, verdict, f'{stop}@{pc}/{opc}' if verdict.startswith('stop') else '', fd,
            save.group(1) if save else 'none', beg.group(1) if beg else '', beg.group(2) if beg else '',
            crc.group(1) if crc else '']

with ThreadPoolExecutor(max_workers=os.cpu_count()) as ex:
    rows = list(ex.map(one, roms))
os.makedirs(os.path.dirname(out), exist_ok=True)
with open(out, 'w') as f:
    f.write('rom\tverdict\tstop\tfirst_display\tsave\tsize\tcode\tcrc\n')
    for r in rows: f.write('\t'.join(r) + '\n')
from collections import Counter
c = Counter(r[1] for r in rows)
print(f'{len(rows)} ROMs, {frames} frames:', dict(c.most_common()))
print('out:', out)
