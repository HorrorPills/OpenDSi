#!/usr/bin/env python3
"""DSi time split by category from the release PC sampler (GBA_PCS* lines in
a TRAP.LOG; pcmap.py maps the buckets to arm9.elf symbols).
Usage: pcscat.py TRAP.LOG arm9.elf   (the elf of the build that made the log)"""
import sys, re, subprocess, collections
out = subprocess.run(['python3',__import__('os').path.join(__import__('os').path.dirname(__file__),'pcmap.py'),sys.argv[1],sys.argv[2]],capture_output=True,text=True).stdout.splitlines()
tot_line=[l for l in out if l.startswith('itcm=')][0]
tot=sum(int(x) for x in re.findall(r'=(\d+)',tot_line))
cat=collections.Counter()
def c(n):
    if n=='[stubs]': return 'mem stubs (ITCM)'
    if n in ('run_arm','run_thumb','exec_arm','gba_run','jit_resume','pipe_fetch','spin_check','spin_timer','spin_vblank','fwin_fill','loop_sync','do_swi','enter_irq','set_cpsr','gba_set_mode','gba_fold'): return 'interpreter'
    if n in ('xlate_enter','get_block','xl_link','xl_cpsr_changed','m4a_try','xv_find','xv_save','afind','aset'): return 'dispatcher'
    if n in ('xtranslate','scan','classify','emit_block','arena_reset','tier_move','stubs_rebuild','slots_evict') or n.startswith('emit_'): return 'translate'
    if 'xl_io' in n or n in ('xl_timer_ctl','io_write16','io_read16','gba_read16','gba_read8','gba_read32','gba_write16','gba_write8','gba_write32','xl_pending'): return 'I/O access'
    if n in ('gba_tick','event_dist_full','gba_event_dist','gba_sync','t_fetch.constprop.0','t_data','t_data.constprop.0','t_fetch','gba_obs_dist','gba_line_dist','tm_update','dma_trigger','dma_run','dma_fast','irq_raise'): return 'events/timing/DMA'
    if n.startswith('gbaa') or n.startswith('psg') or n.startswith('snd') or 'm4a' in n: return 'sound'
    if n.startswith('stage_') or n.startswith('ln_') or n.startswith('gbav') or 'copy_vram' in n or 'render' in n: return 'video'
    if n in ('lz77','cpu_set','huff','rle','bit_unpack','diff_unfilter','gba_hle_swi','swiIntrWait','swiWaitForVBlank'): return 'BIOS HLE / wait'
    if n=='?': return 'unknown (translated tier/arena?)'
    return 'other C'
for l in out:
    m=re.match(r'\s+(\d+)\s+(\S+)',l)
    if m: cat[c(m.group(2))]+=int(m.group(1))
named=sum(cat.values())
m=re.search(r'arena=(\d+)',tot_line); cat['translated code (arena)']+=int(m.group(1))
for k,v in cat.most_common(): print(f"  {k:34s} {100*v/tot:5.1f} %")
print(f"  (total samples {tot}; ITCM/main-RAM names {named}; arena counted separately; NWRAM tier inside 'other' bucket)")
