#!/usr/bin/env python3
"""OpenDSi results database (local: device_logs/results.db, gitignored).
Only CERTAIN results go in (full runs, confirmed A/B, confirmed findings).
Compact output for review every 3 runs.

  resdb.py run <label> <ver> <mode ex|fast> <list> [extra] [--elf X.elf]   ingest device_logs/fast/<label>.tsv (+ .pcs.txt profile)
  resdb.py find <ver> <area> <effect%|-> <status> <text>                  add a finding (status: shipped rejected parked open)
  resdb.py summary                         latest baseline per mode + findings
  resdb.py rom <substring>                 one ROM over all runs
  resdb.py targets [ver]                   where the time goes in ROMs < 60 fps (fast), weighted by the fps gap
  resdb.py trend                           mean fps / ROMs at 60 per run
  resdb.py game <name> <native_fps|-> <verified|variable|unverified> <source> [note]   original GBA render rate (web-verified only)
  resdb.py games                           native render rates
  resdb.py sql "<query>"
picrate.py --db: measured picture rate (Mac probe, bench window) into games.measured.
NOTE: our fps = emulation speed (target 59.73 for every game); native_fps = pictures the game draws per second on a GBA.
"""
import sys, os, sqlite3, subprocess, re
ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..', '..'))
DB = os.path.join(ROOT, 'device_logs', 'results.db')
CATS = ['xl', 'stub', 'interp', 'disp', 'io', 'ev']     # profagg per-ROM columns: translated stubs interp dispatch I/O events

def db():
    c = sqlite3.connect(DB)
    c.executescript('''
    create table if not exists runs(id integer primary key, label text unique, ver text, mode text, list text, extra text,
        n int, exact int, mean real, n60 int, date text default (date('now')));
    create table if not exists rom(run int, name text, fps real, stop text, cpu int, ftmax int, vsync int, played text, primary key(run, name));
    create table if not exists prof(run int, name text, xl real, stub real, interp real, disp real, io real, ev real, primary key(run, name));
    create table if not exists findings(id integer primary key, ver text, area text, effect text, status text, text text,
        date text default (date('now')));
    create table if not exists games(name text primary key, native_fps text, status text, source text, note text,
        date text default (date('now')));''')
    return c

def short(n): return re.sub(r'\.gba$', '', n)[:28]

def ingest(a):
    label, ver, mode, lst = a[:4]; extra = a[4] if len(a) > 4 and not a[4].startswith('--') else ''
    elf = a[a.index('--elf') + 1] if '--elf' in a else os.path.join(ROOT, 'device_logs', 'frozen', f'{ver}_rel.elf')
    tsv = os.path.join(ROOT, 'device_logs', 'fast', label + '.tsv'); pcs = tsv[:-4] + '.pcs.txt'
    play = {}
    ps = os.path.join(ROOT, 'src', 'tools', 'playstatus.tsv')
    if os.path.exists(ps):
        for l in open(ps):
            if l.strip() and not l.startswith('#'): k, v = l.rstrip('\n').split('\t')[:2]; play[k] = v
    rows = []
    for l in open(tsv):
        f = l.rstrip('\n').split('\t')
        if len(f) > 8 and f[0].isdigit():
            name = f[8].split('/')[-1]
            cpu = int(f[12]) // 10 if mode == 'fast' and len(f) > 13 and f[12].isdigit() else None
            ftm = int(f[15]) if mode == 'fast' and len(f) > 15 and f[15].isdigit() else None
            hh = [int(x) for x in f[14].split(',')] if mode == 'fast' and len(f) > 15 else []
            vs = round(100 * sum(hh[:4]) / sum(hh)) if hh and sum(hh) else None
            rows.append((name, int(f[3]) / 10, f[5], cpu, ftm, vs, play.get(name, 'yes')))
    c = db()
    ex = sum(1 for r in rows if r[2] == 'frame_limit')
    cur = c.execute('insert or replace into runs(label, ver, mode, list, extra, n, exact, mean, n60) values (?,?,?,?,?,?,?,?,?)',
                    (label, ver, mode, lst, extra, len(rows), ex, round(sum(r[1] for r in rows) / len(rows), 2),
                     sum(1 for r in rows if r[1] >= 59.8)))
    rid = cur.lastrowid
    c.executemany('insert or replace into rom values (?,?,?,?,?,?,?,?)', [(rid,) + r for r in rows])
    if os.path.exists(pcs) and os.path.exists(elf):
        out = subprocess.run([sys.executable, os.path.join(ROOT, 'src', 'tools', 'profagg.py'), pcs, tsv, elf, '100000', '1'],
                             capture_output=True, text=True).stdout
        for m in re.finditer(r'^\s+[\d.]+ \|\s+([\d.]+)\s+([\d.]+)\s+([\d.]+)\s+([\d.]+)\s+([\d.]+)\s+([\d.]+) \| (.+)$', out, re.M):
            c.execute('insert or replace into prof values (?,?,?,?,?,?,?,?)', (rid, m.group(7)) + tuple(float(m.group(i)) for i in range(1, 7)))
    c.commit()
    print(f'run {label}: {len(rows)} ROMs, {ex} frame_limit, mean {sum(r[1] for r in rows) / len(rows):.2f}, '
          f'profiled {c.execute("select count(*) from prof where run=?", (rid,)).fetchone()[0]}')

def summary():
    c = db()
    for mode in ('ex', 'fast'):
        r = c.execute("select id, label, ver, n, exact, mean, n60 from runs where mode=? and list='all59' order by id desc limit 1", (mode,)).fetchone()
        if r: print(f'{mode:4s} baseline {r[1]} ({r[2]}): {r[3]} ROMs, {r[4]} frame_limit, mean {r[5]}, >=60: {r[6]}')
    print('findings (newest first):')
    for f in c.execute('select ver, area, effect, status, text from findings order by id desc limit 25'):
        print(f'  {f[0]:6s} {f[3]:8s} {f[1]:10s} {f[2]:>7s}  {f[4]}')

def rom(s):
    c = db()
    for r in c.execute("select runs.label, runs.mode, rom.name, rom.fps, rom.stop, rom.cpu, rom.ftmax, rom.vsync, rom.played from rom join runs on runs.id=rom.run "
                       "where rom.name like ? order by rom.name, runs.id", (f'%{s}%',)):
        print(f'{short(r[2]):28s} {r[0]:16s} {r[1]:4s} {r[3]:6.1f} {r[4]:12s}' + (f' cpu {r[5]} ft {r[6]} vs {r[7]}' if r[1] == 'fast' else '') + f' {r[8]}')

def targets(ver=None):
    c = db()
    q = "select id, ver from runs where mode='{}' and list='all59'" + (f" and ver='{ver}'" if ver else '') + ' order by id desc limit 1'
    fr = c.execute(q.format('fast')).fetchone(); er = c.execute(q.format('ex')).fetchone()
    if not fr or not er: print('need an all59 ex + fast run'); return
    slow = c.execute('select name, fps from rom where run=? and fps < 59.8 and played not like "utility%" and played not like "menu%"', (fr[0],)).fetchall()
    tot = dict.fromkeys(CATS, 0.0)
    print(f'fast < 60 ({fr[1]}): {len(slow)} ROMs; exact profile shares, weighted by the fps gap to 60:')
    for name, fps in sorted(slow, key=lambda x: x[1]):
        p = c.execute('select ' + ','.join(CATS) + ' from prof where run=? and name=?', (er[0], name)).fetchone()
        if not p: continue
        gap = (59.8 - fps) / 59.8
        for k, v in zip(CATS, p): tot[k] += v * gap
        nf = c.execute('select native_fps, status, measured from games where name=?', (name,)).fetchone()
        print(f'  {short(name):28s} pic {(nf[2] or "?") if nf else "?":>3s} fast {fps:5.1f} | ' + ' '.join(f'{k} {v:4.1f}' for k, v in zip(CATS, p)))
    s = sum(tot.values()) or 1
    print('weighted impact: ' + ', '.join(f'{k} {100 * v / s:.0f}%' for k, v in sorted(tot.items(), key=lambda x: -x[1])))

def trend():
    for r in db().execute('select label, ver, mode, list, n, exact, mean, n60 from runs order by id'):
        print(f'{r[0]:16s} {r[1]:6s} {r[2]:4s} {r[3]:6s} n {r[4]:2d} fl {r[5]:2d} mean {r[6]:6.2f} >=60 {r[7]}')

if __name__ == '__main__':
    a = sys.argv[1:]
    if not a: print(__doc__); sys.exit()
    {'run': lambda: ingest(a[1:]), 'find': lambda: (db().execute('insert into findings(ver, area, effect, status, text) values (?,?,?,?,?)',
        (a[1], a[2], a[3], a[4], ' '.join(a[5:]))).connection.commit(), print('ok')),
     'summary': summary, 'rom': lambda: rom(a[1]), 'targets': lambda: targets(a[1] if len(a) > 1 else None),
     'trend': trend,
     'game': lambda: (db().execute('insert or replace into games(name, native_fps, status, source, note) values (?,?,?,?,?)',
        (a[1], a[2], a[3], a[4], ' '.join(a[5:]))).connection.commit(), print('ok')),
     'games': lambda: [print(f'{short(r[0]):28s} web {r[1] or "-":>8s} {r[2] or "-":10s} meas {r[5] or "-":>3s}  {r[3] or ""}  {r[4] or ""}') for r in db().execute('select name, native_fps, status, source, note, measured from games order by name')], 'sql': lambda: (lambda c: ([print(*r, sep=' | ') for r in c.execute(a[1])], c.commit()))(db())}[a[0]]()
