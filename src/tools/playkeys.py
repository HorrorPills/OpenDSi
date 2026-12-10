#!/usr/bin/env python3
"""Per-ROM bench key scripts (src/tools/playkeys.tsv). Usage: playkeys.py <rom name> -> DSi key spec."""
import os, sys
TSV = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'playkeys.tsv')
def table():
    t = {}
    for l in open(TSV):
        if l.strip() and not l.startswith('#'):
            f = l.rstrip('\n').split('\t'); t[f[0]] = f[1].strip()
            if len(f) > 2 and f[2].strip(): t[f[0] + '#S'] = int(f[2])
    return t
def keys_for(name, t=None):
    t = t or table(); k = t.get(os.path.basename(name), t['*'])
    assert len(k) < 256, f'key script too long for the DSi: {name}'
    return k
def to_host(spec):
    out = []
    for e in spec.split(','):
        btn, rest = e.split('@'); when, ln = rest.split(':') if ':' in rest else (rest, '4')
        if '/' in when:
            s, r = when.split('/'); step, cnt = r.split('*'); s, step, cnt = int(s), int(step), int(cnt)
            out += [f'{s + k * step}:{btn}:{ln}' for k in range(cnt)]
        else: out.append(f'{when}:{btn}:{ln}')
    return ','.join(out)
def start_for(name, t=None):
    """State frame S: measured window S+120 .. S+420 (default 1380)."""
    t = t or table(); return t.get(os.path.basename(name) + '#S', 1380)
if __name__ == '__main__': print(keys_for(sys.argv[1]))
