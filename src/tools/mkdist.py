#!/usr/bin/env python3
"""Make the release SD package in dist/sd from a verified release build.

Usage: src/tools/mkdist.py <release.nds> [--check]

dist/sd gets: OpenDSi.nds (the given build), OpenDSi/wifi.cfg (empty
template), roms/README.txt. Removed: OpenDSi/host.cfg (it turns on the debug
link to a computer), OpenDSi/test/ (developer test apps), OpenDSi/logs/.
--check: only report what is wrong (exit 1), change nothing.
"""
import os, shutil, sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..', '..'))
DIST = os.path.join(ROOT, 'dist', 'sd')

WIFI_TEMPLATE = """# OpenDSi Wi-Fi settings (optional: OpenDSi plays games without Wi-Fi).
# The DSi supports 2.4 GHz networks only, with open, WEP, WPA, or WPA2 security.
# Leave ssid= empty to use the networks saved in the DSi System Settings.
ssid=
pass=
# Optional: a static address (empty = DHCP)
ip=
gateway=
mask=
dns=
"""

ROMS_README = """Put your own .gba and .nds files here (subfolders are fine).
GBA progress is saved next to each game as a .sav file.
OpenDSi does not include any games. Use copies of games that you own.
"""

FORBIDDEN = ['OpenDSi/host.cfg', 'OpenDSi/test', 'OpenDSi/logs', 'OpenDSi/autorun.txt']


def problems():
    out = []
    for p in FORBIDDEN:
        if os.path.exists(os.path.join(DIST, p)):
            out.append('present: ' + p)
    w = os.path.join(DIST, 'OpenDSi', 'wifi.cfg')
    if os.path.exists(w):
        for line in open(w):
            k, _, v = line.strip().partition('=')
            if not line.startswith('#') and v.strip():
                out.append('wifi.cfg has a value for ' + k)
    for p in ('OpenDSi.nds', 'OpenDSi/wifi.cfg', 'roms/README.txt'):
        if not os.path.exists(os.path.join(DIST, p)):
            out.append('missing: ' + p)
    for dp, dn, fn in os.walk(DIST):
        for f in fn:
            if f.lower().endswith(('.gba', '.sav', '.ss0', '.ss1')):
                out.append('game or save file: ' + os.path.relpath(os.path.join(dp, f), DIST))
    return out


def main():
    args = sys.argv[1:]
    if '--check' in args:
        p = problems()
        print('\n'.join(p) if p else 'DIST OK')
        sys.exit(1 if p else 0)
    if len(args) != 1:
        sys.exit(__doc__)
    nds = args[0]
    head = open(nds, 'rb').read(0x200)
    if len(head) < 0x200:
        sys.exit('not an .nds file: ' + nds)
    for p in FORBIDDEN:
        q = os.path.join(DIST, p)
        if os.path.isdir(q):
            shutil.rmtree(q)
        elif os.path.exists(q):
            os.remove(q)
    os.makedirs(os.path.join(DIST, 'OpenDSi'), exist_ok=True)
    os.makedirs(os.path.join(DIST, 'roms'), exist_ok=True)
    shutil.copyfile(nds, os.path.join(DIST, 'OpenDSi.nds'))
    open(os.path.join(DIST, 'OpenDSi', 'wifi.cfg'), 'w').write(WIFI_TEMPLATE)
    open(os.path.join(DIST, 'roms', 'README.txt'), 'w').write(ROMS_README)
    p = problems()
    print('\n'.join(p) if p else 'DIST OK')
    sys.exit(1 if p else 0)


if __name__ == '__main__':
    main()
