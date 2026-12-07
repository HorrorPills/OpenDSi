#!/usr/bin/env python3
"""Download freely distributable GBA test ROMs and open-source homebrew into
TEST_ROMS/public/ (git-ignored; never committed). Only official sources and
openly licensed or author-released files. Run with: python3 -I fetch_test_roms.py
"""
import io, json, os, sys, urllib.parse, urllib.request, zipfile

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'TEST_ROMS', 'public')
UA = {'User-Agent': 'rom-fetch/1.0'}

def get(url):
    return urllib.request.urlopen(urllib.request.Request(url, headers=UA), timeout=60).read()

def save(rel, data, src, lic, manifest):
    path = os.path.join(ROOT, rel)
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, 'wb') as f:
        f.write(data)
    ok = len(data) > 0xC0 and data[0xB2] == 0x96
    manifest.append((rel, len(data), lic, src, 'gba-header-ok' if ok else 'no-gba-header'))

def raw(repo, path):
    return 'https://raw.githubusercontent.com/%s/HEAD/%s' % (repo, urllib.parse.quote(path))

def unzip_gba(url, sub, lic, manifest):
    z = zipfile.ZipFile(io.BytesIO(get(url)))
    for n in z.namelist():
        if n.lower().endswith('.gba') and '..' not in n and not n.startswith('/'):
            save(os.path.join(sub, os.path.basename(n)), z.read(n), url, lic, manifest)

def main():
    m = []
    # CPU instruction fuzz tests
    for f in ['ARM_Any.gba', 'ARM_DataProcessing.gba', 'FuzzARM.gba', 'THUMB_Any.gba', 'THUMB_DataProcessing.gba']:
        save('tests/fuzzarm/' + f, get(raw('DenSinH/FuzzARM', f)), 'github.com/DenSinH/FuzzARM', 'GPL-3.0', m)
    # hardware timing / DMA / IRQ / timer tests
    tree = json.loads(get('https://api.github.com/repos/nba-emu/hw-test/git/trees/HEAD?recursive=1'))
    for e in tree['tree']:
        if e['path'].endswith('.gba'):
            save('tests/nba-hw/' + e['path'].replace('/', '_'), get(raw('nba-emu/hw-test', e['path'])),
                 'github.com/nba-emu/hw-test', 'BSD-3-Clause', m)
    unzip_gba('https://s3.amazonaws.com/mgba/suite-latest.zip', 'tests/mgba-suite', 'MIT (github.com/mgba-emu/suite)', m)
    unzip_gba('https://www.coranac.com/files/tonc-bin.zip', 'tests/tonc', 'free (Tonc tutorial demos)', m)
    # open-source homebrew games from the gbadev homebrew database
    hh = {'BeatBeast', 'Skyland', 'piuGBA (demo)', 'Apotris', 'Attack on Voxelburg', 'The purple night',
          'Trogdor for Game Boy Advance', 'Solar Guard', 'GBADEV Containers', 'Minicraft for GBA',
          'uCity Advance', 'Galactic Quest', 'The Hat Chooses the Wizard', 'MeteoRain (GBA Jam 2021)', 'xniq'}
    tree = json.loads(get('https://api.github.com/repos/gbadev-org/games/git/trees/HEAD?recursive=1'))
    files = {}
    for e in tree['tree']:
        p = e['path']
        if p.startswith('entries/') and p.count('/') >= 2:
            files.setdefault(p.split('/')[1], []).append((p, e.get('size', 0)))
    for g, fl in sorted(files.items()):
        roms = [(p, s) for p, s in fl if p.lower().endswith('.gba')]
        if not roms:
            continue
        try:
            meta = json.loads(get(raw('gbadev-org/games', 'entries/%s/game.json' % g)))
        except Exception:
            continue
        lic = meta.get('license') or meta.get('gameLicense')
        if meta.get('title') in hh and lic:
            p, _ = max(roms, key=lambda t: t[1])
            name = ''.join(c if c.isalnum() else '_' for c in meta['title']).strip('_') + '.gba'
            save('homebrew/' + name, get(raw('gbadev-org/games', p)), 'github.com/gbadev-org/games ' + g, str(lic), m)
    # author releases
    for repo, lic in [('evanbowman/blind-jump-portable', 'MIT'), ('JeffRuLz/Celeste-Classic-GBA', 'author release')]:
        rel = json.loads(get('https://api.github.com/repos/%s/releases/latest' % repo))
        for a in rel.get('assets', []):
            if a['name'].lower().endswith('.gba'):
                save('homebrew/' + a['name'], get(a['browser_download_url']), 'github.com/' + repo, lic, m)
    with open(os.path.join(ROOT, 'MANIFEST.txt'), 'w') as f:
        for r in m:
            f.write('%s\t%d\t%s\t%s\t%s\n' % r)
    print('files: %d, total %.1f MB, bad headers: %d' % (len(m), sum(r[1] for r in m) / 1e6,
          sum(r[4] != 'gba-header-ok' for r in m)))
    for r in m:
        if r[0].startswith('homebrew/'):
            print('  %-45s %7.0f KB  %s  %s' % (r[0], r[1] / 1024, r[2], r[4]))

if __name__ == '__main__':
    main()
