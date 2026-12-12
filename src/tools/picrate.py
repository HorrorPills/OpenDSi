#!/usr/bin/env python3
"""Measured picture rate per ROM: the Mac probe (exact core) renders every frame of
the DSi bench window (S+120 .. S+420, the game's play keys, playkeys.py) and counts
the frames whose picture differs from the frame before. rate = 59.73 * changes / 299.
A game that draws a new picture every 2nd frame gives ~30. Upper bound of the game's
own render rate (any change counts: HUD, palette cycling); a still scene gives a low value.
Usage: picrate.py [list] [--db]   (list: SD paths, default device_logs/library/prof_list.txt;
       --db: store in results.db games.measured, see resdb.py games)"""
import sys, os, subprocess, sqlite3
from concurrent.futures import ThreadPoolExecutor
sys.path.insert(0, os.path.dirname(__file__)); import playkeys
args = [a for a in sys.argv[1:] if not a.startswith('--')]
lst = args[0] if args else 'device_logs/library/prof_list.txt'
T = playkeys.table()
roms = [os.path.basename(l.strip()) for l in open(lst) if l.strip()]
def one(n):
    k, S = playkeys.keys_for(n, T), playkeys.start_for(n, T)
    e = dict(os.environ, KEYS=playkeys.to_host(k), PICRATE=f'{S + 120},{S + 420}')
    o = subprocess.run(['src/tools/gbaprobe/gbaprobe', 'GBA_NDS_ROMS_FOR_TESTING/GBA/' + n, str(S + 420)],
                       capture_output=True, text=True, env=e).stdout
    r = [l for l in o.splitlines() if l.startswith('PICRATE')]
    return n, (float(r[-1].split('rate=')[1]), int(r[-1].split('changes=')[1].split()[0])) if r else None
with ThreadPoolExecutor(os.cpu_count()) as ex: res = list(ex.map(one, roms))
db = sqlite3.connect('device_logs/results.db') if '--db' in sys.argv else None
if db:
    try: db.execute('alter table games add column measured text')
    except sqlite3.OperationalError: pass
for n, v in sorted(res, key=lambda x: x[1][0] if x[1] else -1):
    print(f'{v[0]:5.1f} {v[1]:4d} {n}' if v else f'  ?        {n}')
    if db and v:
        db.execute('insert into games(name, measured) values (?, ?) on conflict(name) do update set measured=excluded.measured',
                   (n, f'{v[0]:.0f}'))
if db: db.commit()
