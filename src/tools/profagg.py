#!/usr/bin/env python3
"""Library CPU profile: where the DSi time goes, per ROM and over all slow ROMs.
Input: batchpcs.txt (libbatch.sh pulls it; one block per ROM, PC sampler
histograms), batch.tsv (fps), the .elf of the build that ran the batch.
Usage: profagg.py batchpcs.txt batch.tsv build.elf [max_fps=59.5] [top_syms=25]
Each ROM counts with the same weight (shares in % of its own samples)."""
import sys, re, subprocess, collections, glob, os
pcs, tsv, elf = sys.argv[1:4]
maxf = float(sys.argv[4]) if len(sys.argv) > 4 else 59.5
ntop = int(sys.argv[5]) if len(sys.argv) > 5 else 25
nm = ([p for p in glob.glob(os.path.expanduser('~/Toolchains/*/bin/arm-none-eabi-nm'))] + ['arm-none-eabi-nm'])[0]
syms = []
for l in subprocess.run([nm, '-n', '-S', elf], capture_output=True, text=True).stdout.splitlines():
    f = l.split()
    if len(f) == 4 and f[2] in 'tTwW': syms.append((int(f[0], 16), int(f[1], 16), f[3]))
# size-0 symbols (assembly: memcpy/memset, libnds IRQ code) have no '-S' size: nm prints 3 fields.
# They cover up to the next symbol (was: one byte -> 2-5 % of samples 'unknown').
_sz = {a for a, _, _ in syms}
_z = []
for l in subprocess.run([nm, '-n', elf], capture_output=True, text=True).stdout.splitlines():
    f = l.split()
    if len(f) == 3 and f[1] in 'tTwW' and not f[2].startswith('$') and int(f[0], 16) not in _sz: _z.append((int(f[0], 16), f[2]))
_all = sorted([(a, a + sz) for a, sz, _ in syms] + [(a, a) for a, _ in _z])
for a, n in _z:
    nxt = min((b for b, _ in _all if b > a), default=a + 4)
    syms.append((a, min(nxt - a, 0x1000), n))
syms.sort()
def symname(a, stub):
    if stub and stub[0] <= a < stub[1]: return '[stubs]'
    for s, sz, n in syms:
        if s <= a < s + max(sz, 1): return n
    return '?'
def cat(n):
    if n == '[stubs]': return 'mem stubs (ITCM)'
    if n == '[translated]': return 'translated code'
    if n in ('run_arm', 'run_thumb', 'exec_arm', 'gba_run', 'jit_resume', 'pipe_fetch', 'spin_check', 'spin_timer', 'spin_vblank',
             'fwin_fill', 'loop_sync', 'do_swi', 'enter_irq', 'set_cpsr', 'gba_set_mode', 'gba_fold') or n.startswith('t_') and n not in ('t_fetch', 't_data'):
        return 'interpreter'
    if n in ('xlate_enter', 'get_block', 'xl_link', 'xl_cpsr_changed', 'm4a_try', 'xv_find', 'xv_save', 'afind', 'aset', 'dtab_a_put'): return 'dispatcher'
    if n in ('xtranslate', 'scan', 'classify', 'emit_block', 'arena_reset', 'tier_move', 'stubs_rebuild', 'slots_evict') or n.startswith('emit_'): return 'translate'
    if 'xl_io' in n or n in ('xl_timer_ctl', 'io_write16', 'io_read16', 'gba_read16', 'gba_read8', 'gba_read32', 'gba_write16', 'gba_write8',
                             'gba_write32', 'xl_pending'): return 'I/O + slow memory (C)'
    if n in ('gba_tick', 'event_dist_full', 'gba_event_dist', 'gba_sync', 't_fetch.constprop.0', 't_data', 't_data.constprop.0', 't_fetch',
             'gba_obs_dist', 'gba_line_dist', 'tm_update', 'dma_trigger', 'dma_run', 'dma_fast', 'irq_raise'): return 'events/timing/DMA'
    if n.startswith('gbaa') or n.startswith('psg') or n.startswith('snd') or 'm4a' in n: return 'sound'
    if n.startswith('stage_') or n.startswith('ln_') or n.startswith('gbav') or 'copy_vram' in n or 'render' in n: return 'video'
    if n in ('lz77', 'cpu_set', 'huff', 'rle', 'bit_unpack', 'diff_unfilter', 'gba_hle_swi', 'swiIntrWait', 'swiWaitForVBlank', 'bios_irq_hle', 'do_swi'): return 'BIOS HLE / wait'
    if n in ('irqSet', 'irqTable', 'cpuGetTiming', 'cpuStartTiming', 'IntrMain', 'irqHandler', '__libnds_mpu_jump_past_dtcm'):
        return 'host IRQ / libnds'                            # v148t: was 'other C'
    if 'memcpy' in n or 'memset' in n or 'wordset' in n or n.startswith('__ndsabi_') or 'divsi3' in n or 'udivsi3' in n:
        return 'memcpy/memset/divide'
    if n == '?': return 'unknown'
    if n == '?other': return 'other (BIOS, IRQ, misc)'
    return 'other C'
fps = {}
for l in open(tsv):
    x = l.rstrip('\n').split('\t')
    if len(x) > 8:
        try: fps[int(x[0])] = (int(x[3]) / 10, x[8].split('/')[-1])
        except ValueError: pass
roms = []        # (idx, {sym: share}, phases)
cur = None
for l in open(pcs, errors='replace'):
    l = l.rstrip('\n')
    if l.startswith('## '):
        cur = {'idx': int(l.split()[1]), 'stub': None, 'h': [0] * 9, 'c': collections.Counter(), 'tot': 0}
        roms.append(cur); continue
    if cur is None: continue
    m = re.search(r'itcm_stubs=([0-9a-f]+)-([0-9a-f]+)', l)
    if m: cur['stub'] = (int(m.group(1), 16), int(m.group(2), 16))
    if l.startswith('GBA_RATES'): cur['rates'] = dict((k, int(v)) for k, v in re.findall(r'(\w+)=(\d+)', l))
    if l.startswith('GBA_PHASES_RAW'): cur['h'] = [int(v) for v in l.split()[1:]]
    if l.startswith('GBA_PCS '):
        d = dict((k, int(v)) for k, v in re.findall(r'(\w+)=(\d+)', l))
        cur['tot'] = d['itcm'] + d['arena'] + d['mainram'] + d['other'] + d.get('tier', 0)
        cur['c']['[translated]'] += d['arena'] + d.get('tier', 0)
        cur['other_nonw'] = d['other']
    for tag, base, step in (('GBA_PCS_FINE', 0x01000000, 64), ('GBA_PCS_MR256', 0x02000000, 256), ('GBA_PCS_NW256', 0x03700000, 256)):
        if l.startswith(tag):
            for o, c in re.findall(r'([0-9a-f]+):(\d+)', l[len(tag):]):
                a = base + int(o, 16); parts = collections.Counter(symname(a + k, cur['stub']) for k in range(0, step, 16))
                if len(parts) > 1: parts.pop('?', None)       # padding between hot functions never runs: the bin's
                ws = sum(parts.values())                      # samples go to the code slices in it
                for n, w in parts.items(): cur['c'][n] += int(c) * w / ws
                if tag == 'GBA_PCS_NW256': cur['other_nonw'] -= int(c)
    if l.startswith('GBA_PCS_NW256'): cur['c']['?other'] += max(cur['other_nonw'], 0)
slow = [r for r in roms if r['tot'] and r['idx'] in fps and fps[r['idx']][0] < maxf]
print(f'{len(slow)} ROMs with avg < {maxf} fps (of {len(roms)} profiled); every ROM weighted the same')
ph_names = ['other', 'interp', 'native', 'dispatch', 'transl', 'halt', 'sync', 'frame', 'sd']
ph = collections.Counter(); cs = collections.Counter(); ss = collections.Counter()
for r in slow:
    ht = sum(r['h']) or 1
    for i, v in enumerate(r['h']): ph[ph_names[i]] += 100 * v / ht / len(slow)
    for n, v in r['c'].items():
        s = 100 * v / r['tot'] / len(slow)
        ss[n] += s; cs[cat(n)] += s
print('\nphase (what the GBA side was doing), avg %:')
for k, v in ph.most_common(): print(f'  {k:12s} {v:5.1f}')
print('\nPC category (where the DSi CPU was), avg %:')
for k, v in cs.most_common(): print(f'  {k:28s} {v:5.1f}')
print(f'\ntop {ntop} symbols, avg %:')
for k, v in ss.most_common(ntop): print(f'  {v:5.1f}  {k}')
print('\nper ROM: fps | translated stubs interp dispatch I/O events | name')
for r in sorted(slow, key=lambda r: fps[r['idx']][0]):
    c = collections.Counter()
    for n, v in r['c'].items(): c[cat(n)] += 100 * v / r['tot']
    print(f"  {fps[r['idx']][0]:5.1f} | {c['translated code']:5.1f} {c['mem stubs (ITCM)']:5.1f} {c['interpreter']:5.1f} "
          f"{c['dispatcher']:5.1f} {c['I/O + slow memory (C)']:5.1f} {c['events/timing/DMA']:5.1f} | {fps[r['idx']][1]}")
# PROFSYM=a,b,...: per-ROM share (%) of these symbols, sorted by the first.
if os.environ.get('PROFSYM'):
    want = os.environ['PROFSYM'].split(',')
    print('\nper ROM: ' + ' '.join(f'{w[:12]:>12s}' for w in want) + ' |  fps | irq/f pass/f | name')
    rows = [(r, [100 * r['c'].get(w, 0) / r['tot'] for w in want]) for r in slow]
    for r, v in sorted(rows, key=lambda x: -x[1][0]):
        print('         ' + ' '.join(f'{x:12.1f}' for x in v) + f" | {fps[r['idx']][0]:4.1f} | {r.get('rates', {}).get('irqs_pf', -1):5d} {r.get('rates', {}).get('passes_pf', -1):6d} | {fps[r['idx']][1]}")
