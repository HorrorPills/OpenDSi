/* OpenDSi: copy of BlocksDS sys/crts/ds_arm9.ld, modified: segment and section .nwram (code in DSi WRAM-C); .tbss without ALIGN(4) address (it follows .nwram's load copy) */
/* Copyright (C) 2014-2024 Free Software Foundation, Inc.
   Copying and distribution of this script, with or without modification,
   are permitted in any medium without royalty provided the copyright
   notice and this notice are preserved.  */

/* SPDX-License-Identifier: MPL-2.0 AND FSFAP */

OUTPUT_FORMAT("elf32-littlearm", "elf32-bigarm", "elf32-littlearm")
OUTPUT_ARCH(arm)
ENTRY(_start)

/* User-configurable symbols. */

/* DTCM data area size. */
/* If zero, DTCM data is placed at the beginning of the DTCM block, rather than the end. */
PROVIDE(__dtcm_data_size = 0);
ASSERT((__dtcm_data_size & 3) == 0, "__dtcm_data_size must be a multiple of 4");

/* DLDI driver area size. */
PROVIDE(__dldi_size = 16384);

/* The size, in bytes, of the reserved section at the end of DTCM. */
/* Traditionally, ARM9 reserves 0x40 bytes here. */
PROVIDE(__dtcm_reserved_size = 0x40);
ASSERT((__dtcm_reserved_size & 3) == 0, "__dtcm_reserved_size must be a multiple of 4");

/* ARM supervisor (SWI calls) stack size. */
PROVIDE(__svc_stack_size = 0x100);
ASSERT((__svc_stack_size & 3) == 0, "__svc_stack_size must be a multiple of 4");

/* ARM interrupt handler stack size. */
PROVIDE(__irq_stack_size = 0x100);
ASSERT((__irq_stack_size & 3) == 0, "__irq_stack_size must be a multiple of 4");

/* ARM user stack size. Used only for stack smash validation at link time. */
PROVIDE(__usr_stack_size = 0);
ASSERT((__usr_stack_size & 3) == 0, "__usr_stack_size must be a multiple of 4");

__ewram_end	=	ORIGIN(ewram) + LENGTH(ewram);
__eheap_end	=	ORIGIN(ewram) + LENGTH(ewram);

__dtcm_start	=	ORIGIN(dtcm); /* Start of DTCM area. Must point to the beginning of DTCM memory. */
__dtcm_top	=	ORIGIN(dtcm) + LENGTH(dtcm); /* Top of DTCM area. */
__irq_flags	=	__dtcm_top - 0x08;
__irq_vector	=	__dtcm_top - 0x04;

__sp_svc	=	__dtcm_top - __dtcm_reserved_size; /* Top of SVC mode stack. */
__sp_irq	=	__sp_svc - __svc_stack_size; /* Top of IRQ mode stack. */
__sp_usr	=	__sp_irq - __irq_stack_size - __dtcm_data_size; /* Top of user stack. */

__dtcm_data_start = __dtcm_data_size > 0 ? __sp_usr : ORIGIN(dtcm); /* Start of DTCM data section. */
__dtcm_data_top = __dtcm_data_size > 0 ? __sp_irq - __irq_stack_size : __sp_usr - __usr_stack_size; /* Top of DTCM data section. */

__dldi_log2_size = LOG2CEIL(__dldi_size + 1) - 1;

PHDRS {
    main    PT_LOAD FLAGS(7);
    nwram   PT_LOAD FLAGS(7);   /* OpenDSi: segments in load-address order (ndstool) */
    nwx      PT_LOAD FLAGS(7);
    dtcm    PT_LOAD FLAGS(7);
    itcm    PT_LOAD FLAGS(7);
    twl     PT_LOAD FLAGS(0x100007); /* (DSi flag for ndstool | 7) */
}

SECTIONS
{
    /* Secure area reserved space */
    .secure : { *(.secure) } >ewram :main = 0

    .crt0	:
    {
        __text_start = . ;
        KEEP (*(.crt0))
        . = ALIGN(4);  /* REQUIRED. LD is flaky without it. */
    } >ewram :main = 0x00

    /* Create DLDI driver area. It should be zero-byte if DLDI code
       is not present, but set to an user-provided size if it is
           present. */
    .dldi :
    {
        __dldi_start = .;
        *(.dldi)
        . = ALIGN(4);

        __dldi_data_end = .;
        __dldi_end = __dldi_data_end > __dldi_start ? __dldi_start + __dldi_size : __dldi_start;
        . = __dldi_end;
        . = ALIGN(4);
    } >ewram :main = 0x00

    .plt : { *(.plt) } >ewram :main = 0xff

    .init :
    {
        KEEP (*(SORT_NONE(.init)))
    } >ewram :main

    .text :   /* ALIGN (4): */
    {
        /* HOT_MAIN_BEGIN (src/tools/hotlayout.py: do not edit by hand) */
        __hot_main_start = .;
        . = ALIGN(32); __hm_0 = .; *libgcc.a:_udivsi3.o(.text) . = MAX(., __hm_0 + 0x240);
        . = ALIGN(32); __hm_1 = .; *libgcc.a:_divsi3.o(.text) . = MAX(., __hm_1 + 0x280);
        . = ALIGN(32); __hm_2 = .; *libgcc.a:_udivmoddi4.o(.text) . = MAX(., __hm_2 + 0x1e0);
        . = ALIGN(32); __hm_3 = .; *(.text.gbaa_frame) . = MAX(., __hm_3 + 0x360);
        . = ALIGN(32); __hm_4 = .; *(.text.rd32) . = MAX(., __hm_4 + 0x60);
        . = ALIGN(32); __hm_5 = .; *(.text.page_miss) . = MAX(., __hm_5 + 0x140);
        . = ALIGN(32); __hm_6 = .; *(.text.script_keys) . = MAX(., __hm_6 + 0x300);
        . = ALIGN(32); __hm_7 = .; *(.text.on_frame_body) . = MAX(., __hm_7 + 0x320);
        . = ALIGN(32); __hm_8 = .; *(.text.psg_frame) . = MAX(., __hm_8 + 0x460);
        . = ALIGN(32); __hm_9 = .; *(.text.gbav_stop) . = MAX(., __hm_9 + 0xc0);
        . = ALIGN(32); __hm_10 = .; *(.text.E) . = MAX(., __hm_10 + 0xa0);
        . = ALIGN(32); __hm_11 = .; *(.text.classify) . = MAX(., __hm_11 + 0x420);
        . = ALIGN(32); __hm_12 = .; *(.text.rom_thumb) . = MAX(., __hm_12 + 0xa0);
        . = ALIGN(32); __hm_13 = .; *(.text.slots_evict) . = MAX(., __hm_13 + 0x100);
        . = ALIGN(32); __hm_14 = .; *(.text.bad_gen) . = MAX(., __hm_14 + 0x80);
        . = ALIGN(32); __hm_15 = .; *(.text.xl_timer_ctl) . = MAX(., __hm_15 + 0x200);
        . = ALIGN(32); __hm_16 = .; *(.text.reach) . = MAX(., __hm_16 + 0xe0);
        . = ALIGN(32); __hm_17 = .; *(.text.cart_read16) . = MAX(., __hm_17 + 0xc0);
        . = ALIGN(32); __hm_18 = .; *(.text.plain_span) . = MAX(., __hm_18 + 0x160);
        . = ALIGN(32); __hm_19 = .; *(.text.do_swi) . = MAX(., __hm_19 + 0x120);
        . = ALIGN(32); __hm_20 = .; *(.text.rot_read32) . = MAX(., __hm_20 + 0x100);
        . = ALIGN(32); __hm_21 = .; *(.text.lz77) . = MAX(., __hm_21 + 0x320);
        . = ALIGN(32); __hm_22 = .; *(.text.gba_hle_swi) . = MAX(., __hm_22 + 0x1180);   /* T243: huff moved out: what follows stays */
        . = ALIGN(32); __hm_23 = .; *(.text.cothread_yield_irq) . = MAX(., __hm_23 + 0xe0);
        . = ALIGN(32); __hm_24 = .; *(.text.cothread_start) . = MAX(., __hm_24 + 0x1a0);
        . = ALIGN(32); __hm_25 = .; *(.text.timerStart) . = MAX(., __hm_25 + 0xa0);
        . = ALIGN(32); __hm_26 = .; *(.text.timerStop) . = MAX(., __hm_26 + 0x80);
        . = ALIGN(32); __hm_27 = .; *(.text.cpuStartTiming) . = MAX(., __hm_27 + 0xa0);
        . = ALIGN(32); __hm_28 = .; *(.text.cpuGetTiming) . = MAX(., __hm_28 + 0x80);
        . = ALIGN(32); __hm_29 = .; *(.text.irqSet) . = MAX(., __hm_29 + 0xe0);
        . = ALIGN(32); __hm_30 = .; *(.text.strtoul) . = MAX(., __hm_30 + 0x180);
        . = ALIGN(32);
        __hot_main_end = .;
        /* HOT_MAIN_END */
        /* WARM_PIN_BEGIN (src/tools/warmpin.py: do not edit by hand) */
        __wp_0_pad = (0x3bc - ABSOLUTE(.)) & 0x7FF; . = . + __wp_0_pad; *(.text.call_on_stack .text.unlikely.call_on_stack) /* 0x3bc */
        __wp_1_pad = (0x3d4 - ABSOLUTE(.)) & 0x7FF; . = . + __wp_1_pad; *(.text.on_swi .text.unlikely.on_swi) /* 0x3d4 */
        __wp_2_pad = (0x3d8 - ABSOLUTE(.)) & 0x7FF; . = . + __wp_2_pad; *(.text.state_crc .text.unlikely.state_crc) /* 0x3d8 */
        __wp_3_pad = (0x46c - ABSOLUTE(.)) & 0x7FF; . = . + __wp_3_pad; *(.text.run_entry .text.unlikely.run_entry) /* 0x46c */
        __wp_4_pad = (0x47c - ABSOLUTE(.)) & 0x7FF; . = . + __wp_4_pad; *(.text.clock_now .text.unlikely.clock_now) /* 0x47c */
        __wp_5_pad = (0x4b0 - ABSOLUTE(.)) & 0x7FF; . = . + __wp_5_pad; *(.text.prof_ticks .text.unlikely.prof_ticks) /* 0x4b0 */
        __wp_6_pad = (0x4b8 - ABSOLUTE(.)) & 0x7FF; . = . + __wp_6_pad; *(.text.on_poll .text.unlikely.on_poll) /* 0x4b8 */
        __wp_7_pad = (0x4d4 - ABSOLUTE(.)) & 0x7FF; . = . + __wp_7_pad; *(.text.save_flush .text.unlikely.save_flush) /* 0x4d4 */
        __wp_8_pad = (0x59c - ABSOLUTE(.)) & 0x7FF; . = . + __wp_8_pad; *(.text.run_common .text.unlikely.run_common) /* 0x59c */
        __wp_9_pad = (0x4b4 - ABSOLUTE(.)) & 0x7FF; . = . + __wp_9_pad; *(.text.on_frame_aux .text.unlikely.on_frame_aux) /* 0x4b4 */
        __wp_10_pad = (0x3c0 - ABSOLUTE(.)) & 0x7FF; . = . + __wp_10_pad; *(.text.src_ptr .text.unlikely.src_ptr) /* 0x3c0 */
        __wp_11_pad = (0x3fc - ABSOLUTE(.)) & 0x7FF; . = . + __wp_11_pad; *(.text.rom_arm .text.unlikely.rom_arm) /* 0x3fc */
        __wp_12_pad = (0x450 - ABSOLUTE(.)) & 0x7FF; . = . + __wp_12_pad; *(.text.emit_tx .text.unlikely.emit_tx) /* 0x450 */
        __wp_13_pad = (0x534 - ABSOLUTE(.)) & 0x7FF; . = . + __wp_13_pad; *(.text.slot_note .text.unlikely.slot_note) /* 0x534 */
        __wp_14_pad = (0x5c0 - ABSOLUTE(.)) & 0x7FF; . = . + __wp_14_pad; *(.text.rd_drop .text.unlikely.rd_drop) /* 0x5c0 */
        __wp_15_pad = (0x60c - ABSOLUTE(.)) & 0x7FF; . = . + __wp_15_pad; *(.text.xl_dyn_fill .text.unlikely.xl_dyn_fill) /* 0x60c */
        __wp_16_pad = (0x658 - ABSOLUTE(.)) & 0x7FF; . = . + __wp_16_pad; *(.text.xl_dma_store .text.unlikely.xl_dma_store) /* 0x658 */
        __wp_17_pad = (0x69c - ABSOLUTE(.)) & 0x7FF; . = . + __wp_17_pad; *(.text.xl_dma_ok .text.unlikely.xl_dma_ok) /* 0x69c */
        __wp_18_pad = (0x098 - ABSOLUTE(.)) & 0x7FF; . = . + __wp_18_pad; *(.text.tier_room .text.unlikely.tier_room) /* 0x98 */
        __wp_19_pad = (0x02c - ABSOLUTE(.)) & 0x7FF; . = . + __wp_19_pad; *(.text.trefill_k.constprop.0 .text.unlikely.trefill_k.constprop.0) /* 0x2c */
        __wp_20_pad = (0x088 - ABSOLUTE(.)) & 0x7FF; . = . + __wp_20_pad; *(.text.ldr_const.constprop.2 .text.unlikely.ldr_const.constprop.2) /* 0x88 */
        __wp_21_pad = (0x0d4 - ABSOLUTE(.)) & 0x7FF; . = . + __wp_21_pad; *(.text.src_reg .text.unlikely.src_reg) /* 0xd4 */
        __wp_22_pad = (0x140 - ABSOLUTE(.)) & 0x7FF; . = . + __wp_22_pad; *(.text.exit_dyn .text.unlikely.exit_dyn) /* 0x140 */
        __wp_23_pad = (0x2ec - ABSOLUTE(.)) & 0x7FF; . = . + __wp_23_pad; *(.text.ldr_const.constprop.1 .text.unlikely.ldr_const.constprop.1) /* 0x2ec */
        __wp_24_pad = (0x334 - ABSOLUTE(.)) & 0x7FF; . = . + __wp_24_pad; *(.text.ldr_const.constprop.0 .text.unlikely.ldr_const.constprop.0) /* 0x334 */
        __wp_25_pad = (0x37c - ABSOLUTE(.)) & 0x7FF; . = . + __wp_25_pad; *(.text.exit_to.constprop.0 .text.unlikely.exit_to.constprop.0) /* 0x37c */
        __wp_26_pad = (0x38c - ABSOLUTE(.)) & 0x7FF; . = . + __wp_26_pad; *(.text.exit_link .text.unlikely.exit_link) /* 0x38c */
        __wp_27_pad = (0x414 - ABSOLUTE(.)) & 0x7FF; . = . + __wp_27_pad; *(.text.exit_branch.constprop.0 .text.unlikely.exit_branch.constprop.0) /* 0x414 */
        __wp_28_pad = (0x444 - ABSOLUTE(.)) & 0x7FF; . = . + __wp_28_pad; *(.text.emit_const .text.unlikely.emit_const) /* 0x444 */
        __wp_29_pad = (0x478 - ABSOLUTE(.)) & 0x7FF; . = . + __wp_29_pad; *(.text.add_tex .text.unlikely.add_tex) /* 0x478 */
        __wp_30_pad = (0x4bc - ABSOLUTE(.)) & 0x7FF; . = . + __wp_30_pad; *(.text.tier_move .text.unlikely.tier_move) /* 0x4bc */
        __wp_31_pad = (0x758 - ABSOLUTE(.)) & 0x7FF; . = . + __wp_31_pad; *(.text.jita_tier_log .text.unlikely.jita_tier_log) /* 0x758 */
        __wp_32_pad = (0x7dc - ABSOLUTE(.)) & 0x7FF; . = . + __wp_32_pad; *(.text.jita_alloc .text.unlikely.jita_alloc) /* 0x7dc */
        __wp_33_pad = (0x050 - ABSOLUTE(.)) & 0x7FF; . = . + __wp_33_pad; *(.text.jita_init .text.unlikely.jita_init) /* 0x50 */
        __wp_34_pad = (0x530 - ABSOLUTE(.)) & 0x7FF; . = . + __wp_34_pad; *(.text.gba_analyze .text.unlikely.gba_analyze) /* 0x530 */
        __wp_35_pad = (0x0c8 - ABSOLUTE(.)) & 0x7FF; . = . + __wp_35_pad; *(.text.ee_write_bit .text.unlikely.ee_write_bit) /* 0xc8 */
        __wp_36_pad = (0x0ec - ABSOLUTE(.)) & 0x7FF; . = . + __wp_36_pad; *(.text.rom_load .text.unlikely.rom_load) /* 0xec */
        __wp_37_pad = (0x168 - ABSOLUTE(.)) & 0x7FF; . = . + __wp_37_pad; *(.text.cart_write16 .text.unlikely.cart_write16) /* 0x168 */
        __wp_38_pad = (0x1b0 - ABSOLUTE(.)) & 0x7FF; . = . + __wp_38_pad; *(.text.ee_split.constprop.0 .text.unlikely.ee_split.constprop.0) /* 0x1b0 */
        __wp_39_pad = (0x208 - ABSOLUTE(.)) & 0x7FF; . = . + __wp_39_pad; *(.text.ee_command .text.unlikely.ee_command) /* 0x208 */
        __wp_40_pad = (0x3ec - ABSOLUTE(.)) & 0x7FF; . = . + __wp_40_pad; *(.text.ee_read_bit .text.unlikely.ee_read_bit) /* 0x3ec */
        __wp_41_pad = (0x44c - ABSOLUTE(.)) & 0x7FF; . = . + __wp_41_pad; *(.text.gba_mem_alloc .text.unlikely.gba_mem_alloc) /* 0x44c */
        __wp_42_pad = (0x684 - ABSOLUTE(.)) & 0x7FF; . = . + __wp_42_pad; *(.text.gba_mem_free .text.unlikely.gba_mem_free) /* 0x684 */
        __wp_43_pad = (0x6bc - ABSOLUTE(.)) & 0x7FF; . = . + __wp_43_pad; *(.text.gba_dma_reset .text.unlikely.gba_dma_reset) /* 0x6bc */
        __wp_44_pad = (0x6d0 - ABSOLUTE(.)) & 0x7FF; . = . + __wp_44_pad; *(.text.gba_ev_probe_dmac .text.unlikely.gba_ev_probe_dmac) /* 0x6d0 */
        __wp_45_pad = (0x118 - ABSOLUTE(.)) & 0x7FF; . = . + __wp_45_pad; *(.text.pipe_fetch.constprop.0 .text.unlikely.pipe_fetch.constprop.0) /* 0x118 */
        __wp_46_pad = (0x164 - ABSOLUTE(.)) & 0x7FF; . = . + __wp_46_pad; *(.text.pipe_guard.constprop.0 .text.unlikely.pipe_guard.constprop.0) /* 0x164 */
        __wp_47_pad = (0x184 - ABSOLUTE(.)) & 0x7FF; . = . + __wp_47_pad; *(.text.gba_reset .text.unlikely.gba_reset) /* 0x184 */
        __wp_48_pad = (0x648 - ABSOLUTE(.)) & 0x7FF; . = . + __wp_48_pad; *(.text.gba_soft_reset .text.unlikely.gba_soft_reset) /* 0x648 */
        __wp_49_pad = (0x6bc - ABSOLUTE(.)) & 0x7FF; . = . + __wp_49_pad; *(.text.to_regs .text.unlikely.to_regs) /* 0x6bc */
        __wp_50_pad = (0x1b0 - ABSOLUTE(.)) & 0x7FF; . = . + __wp_50_pad; *(.text.cpu_set .text.unlikely.cpu_set) /* 0x1b0 */
        __wp_51_pad = (0x388 - ABSOLUTE(.)) & 0x7FF; . = . + __wp_51_pad; *(.text.diff_unfilter.constprop.0 .text.unlikely.diff_unfilter.constprop.0) /* 0x388 */
        __wp_52_pad = (0x598 - ABSOLUTE(.)) & 0x7FF; . = . + __wp_52_pad; *(.text.__aeabi_memmove .text.unlikely.__aeabi_memmove) /* 0x598 */
        __wp_53_pad = (0x5b4 - ABSOLUTE(.)) & 0x7FF; . = . + __wp_53_pad; *(.text.__aeabi_memset .text.unlikely.__aeabi_memset) /* 0x5b4 */
        __wp_54_pad = (0x5d8 - ABSOLUTE(.)) & 0x7FF; . = . + __wp_54_pad; *(.text.__aeabi_memset8 .text.unlikely.__aeabi_memset8) /* 0x5d8 */
        __wp_55_pad = (0x5e8 - ABSOLUTE(.)) & 0x7FF; . = . + __wp_55_pad; *(.text.__ndsabi_lwordset4 .text.unlikely.__ndsabi_lwordset4) /* 0x5e8 */
        __wp_56_pad = (0x660 - ABSOLUTE(.)) & 0x7FF; . = . + __wp_56_pad; *(.text.memset .text.unlikely.memset) /* 0x660 */
        __wp_57_pad = (0x67c - ABSOLUTE(.)) & 0x7FF; . = . + __wp_57_pad; *(.text.__aeabi_memcpy .text.unlikely.__aeabi_memcpy) /* 0x67c */
        __wp_58_pad = (0x6b4 - ABSOLUTE(.)) & 0x7FF; . = . + __wp_58_pad; *(.text.__aeabi_memcpy8 .text.unlikely.__aeabi_memcpy8) /* 0x6b4 */
        __wp_59_pad = (0x720 - ABSOLUTE(.)) & 0x7FF; . = . + __wp_59_pad; *(.text.__ndsabi_memcpy2 .text.unlikely.__ndsabi_memcpy2) /* 0x720 */
        __wp_60_pad = (0x758 - ABSOLUTE(.)) & 0x7FF; . = . + __wp_60_pad; *(.text.memcpy .text.unlikely.memcpy) /* 0x758 */
        __wp_61_pad = (0x56c - ABSOLUTE(.)) & 0x7FF; . = . + __wp_61_pad; *(.text.scanKeys .text.unlikely.scanKeys) /* 0x56c */
        __wp_62_pad = (0x638 - ABSOLUTE(.)) & 0x7FF; . = . + __wp_62_pad; *(.text.keysHeld .text.unlikely.keysHeld) /* 0x638 */
        __wp_63_pad = (0x644 - ABSOLUTE(.)) & 0x7FF; . = . + __wp_63_pad; *(.text.keysDown .text.unlikely.keysDown) /* 0x644 */
        __wp_64_pad = (0x650 - ABSOLUTE(.)) & 0x7FF; . = . + __wp_64_pad; *(.text.keysDownRepeat .text.unlikely.keysDownRepeat) /* 0x650 */
        __wp_65_pad = (0x670 - ABSOLUTE(.)) & 0x7FF; . = . + __wp_65_pad; *(.text.keysSetRepeat .text.unlikely.keysSetRepeat) /* 0x670 */
        __wp_66_pad = (0x6a4 - ABSOLUTE(.)) & 0x7FF; . = . + __wp_66_pad; *(.text.setTransferInputData .text.unlikely.setTransferInputData) /* 0x6a4 */
        __wp_67_pad = (0x4f8 - ABSOLUTE(.)) & 0x7FF; . = . + __wp_67_pad; *(.text.cothread_create .text.unlikely.cothread_create) /* 0x4f8 */
        __wp_68_pad = (0x574 - ABSOLUTE(.)) & 0x7FF; . = . + __wp_68_pad; *(.text.cothread_yield .text.unlikely.cothread_yield) /* 0x574 */
        __wp_69_pad = (0x594 - ABSOLUTE(.)) & 0x7FF; . = . + __wp_69_pad; *(.text.__ndsabi_coro_make_noctx .text.unlikely.__ndsabi_coro_make_noctx) /* 0x594 */
        __wp_70_pad = (0x5bc - ABSOLUTE(.)) & 0x7FF; . = . + __wp_70_pad; *(.text.irqInit .text.unlikely.irqInit) /* 0x5bc */
        __wp_71_pad = (0x604 - ABSOLUTE(.)) & 0x7FF; . = . + __wp_71_pad; *(.text.dmaStopSafe .text.unlikely.dmaStopSafe) /* 0x604 */
        __wp_72_pad = (0x660 - ABSOLUTE(.)) & 0x7FF; . = . + __wp_72_pad; *(.text.__ndsabi_coro_yield .text.unlikely.__ndsabi_coro_yield) /* 0x660 */
        __wp_73_pad = (0x67c - ABSOLUTE(.)) & 0x7FF; . = . + __wp_73_pad; *(.text.__ndsabi_coro_pop_noctx .text.unlikely.__ndsabi_coro_pop_noctx) /* 0x67c */
        /* WARM_PIN_END */
        *(EXCLUDE_FILE(*.itcm* *.twl*) .text)
        *(EXCLUDE_FILE(*.itcm* *.twl*) .stub)
        /* T225: the menu, the network and the clock may grow: they have a fixed area here and one after the cold code.
           What follows stays at its address (cache sets). An error "backwards" here: move functions to the second area. */
        *source/crash.c.o(.text.*) *source/telemetry.c.o(.text.*)
        *source/clock.c.o(.text.clock_zone .text.clock_set_zone .text.clock_start .text.clock_text .text.clock_state .text.days_from_civil .text.sunday)
        . = 0x16b30;    /* 0x0201b650 */
        *source/nds_loader.c.o(.text.*) *source/nds_patch.c.o(.text.*)
        *source/main.c.o(.text.cp15_c1_rr .text.ui_hook .text.net_run_request .text.set_msg .text.set_gv_apply .text.has_ext .text.launch_path_ok .text.entry_cmp .text.afterrun_restart .text.read_dir .text.draw_top .text.redraw .text.settings_ui .text.video_init .text.run_gba .text.run_file .text.autorun)
        . = 0x1af44;    /* 0x0201fa64 */
        *source/main.c.o(.text.set_hw_apply .text.bot_put .text.startup.main)
        *source/gba_run.c.o(.text.*) *source/nwcode.c.o(.text.*)
        . = 0x1bdcc;    /* 0x020208ec */
        *source/net.c.o(.text.*) *source/clock.c.o(.text.*)
        *source/main.c.o(.text.*)
        *source/ui.c.o(.text.ui_* .text.bro_* .text.home_*)
        *(.text.fatInitLookupCache)     /* T270 */
        . = 0x20914;    /* 0x02025434 */
        *(EXCLUDE_FILE(*.itcm* *.twl* *source/ui.c.o *source/upload.c.o *source/update.c.o) .text.*)
        /* .gnu.warning sections are handled specially by elf32.em.  */
        *(EXCLUDE_FILE(*.twl*) .gnu.warning)
        *(EXCLUDE_FILE(*.twl*) .gnu.linkonce.t*)
        *(.glue_7)
        *(.glue_7t)
        . = ALIGN(4);  /* REQUIRED. LD is flaky without it. */
        /* OpenDSi v144: cold main-RAM code (GBA_COLD: tests, savestates) in a
           fixed 4 KB area at the end: new cold code does not move the hot code
           before it, and all after it moves by exactly 4 KB (same cache sets). */
        /* v152e: the NDS boot stub (copied into ITCM before it runs: nds_loader.c;
           before the cold pad: it does not move the cold area) */
        /* T62: rare main-RAM code placed here: the cold pad below absorbs its size,
           so no other main-RAM code moves */
        *(.late9 .late9.*)
        . = ALIGN(4);
        __boot9_lo = .;
        KEEP(*(.boot9))
        . = ALIGN(4);
        __boot9_hi = .;
        /* T72c. New run builder uses the existing space before the cold area. */
        *(.linepad .linepad.*)
        /* v152e: the cold area (and the main-RAM veneers after .coldtail) at the v152a I-cache
           sets (address mod 2 KB): code growth before it does not move the veneers' sets. */
        __cold_pad = (0x4d8 - ABSOLUTE(.)) & 0x7FF; . = . + __cold_pad;
        __cold_start = .;
        *(.coldtail)
        . = ALIGN(4);
        __cold_end = .;
        . = __cold_start + 0x1000;
        /* T70: rare frontend code and data after the fixed cold area: only .rodata (2 KB aligned)
           and what follows it can move, by whole 2 KB (same cache sets). */
        *source/gba_video.c.o(.late9x)
        . = MAX(., __cold_start + 0x1918);
        *(.late9x .late9x.*)
        . = ALIGN(4);
        *source/ui.c.o(.text.*) *source/upload.c.o(.text.*) *source/update.c.o(.text.*) *source/nds_patch.c.o(.text_sdk5)
        *(.latez)                   /* T239: after all: nothing moves */
        *swiIntrWait.c.o(.itcm .itcm.*)   /* T245: the VBlank wait of the menu: its ITCM room is for hot game code */
    } >ewram :main = 0xff
    ASSERT(__cold_end <= __cold_start + 0x1000, "OpenDSi: .coldtail is over 4 KB (raise the area by 4 KB)")

    .fini           :
    {
        KEEP (*(.fini))
    } >ewram :main =0xff

    __text_end = . ;

    /* v148h: fixed cache sets for the hot constant tables. .rodata starts on a
       2 KB boundary (the D-cache way) with the GBA core's and the translator's
       tables first, so code growth before them cannot move their sets
       (v148f: +0xB0 here cost 1.3 % in exact mode, layoutcheck did not see it). */
    .rodata ALIGN(2048) :
    {
        __pad0 = .;
        KEEP(*(.padcode .padcode.*))            /* T220: rare code in the filler: nothing else moves (also not the linker's jump stubs) */
        . = __pad0 + 1136;   /* v148k: core tables on the v148e cache sets (A/B: v148h placement -1 %) */
        __rodata_hot = ABSOLUTE(.);
        *gbacore/*.c.o(.rodata .rodata.*)
        *source/xlate.c.o(.rodata .rodata.*)
        *(EXCLUDE_FILE(*.twl*) .rodata)
        *all.rodata*(*)
        *(EXCLUDE_FILE(*.twl*) .roda)
        *source/crash.c.o(.rodata.*) *source/telemetry.c.o(.rodata.*) *source/nds_loader.c.o(.rodata.*) *source/nds_patch.c.o(.rodata.*) *source/main.c.o(.rodata.*) *source/gba_run.c.o(.rodata.*) *source/nwcode.c.o(.rodata.*)
        __ui_0_pad = (0x298 - ABSOLUTE(.)) & 0x7FF; . = . + __ui_0_pad;
        *source/psg.c.o(.rodata.*)
        __ui_1_pad = (0x3c0 - ABSOLUTE(.)) & 0x7FF; . = . + __ui_1_pad;
        *(EXCLUDE_FILE(*.twl* *source/ui.c.o *source/ui_gfx.c.o *source/net.c.o *source/clock.c.o *source/upload.c.o *source/upload_page.c.o *source/update.c.o) .rodata.*)
        *source/clock.c.o(.rodata.*) *source/net.c.o(.rodata.*) *source/ui.c.o(.rodata.*) *source/ui_gfx.c.o(.rodata.*) *source/upload.c.o(.rodata.*) *source/upload_page.c.o(.rodata.*) *source/update.c.o(.rodata.*)
        *(EXCLUDE_FILE(*.twl*) .gnu.linkonce.r*)
        SORT(CONSTRUCTORS)
        . = ALIGN(4);   /* REQUIRED. LD is flaky without it. */
    } >ewram :main = 0xff

    .ARM.extab   : { *(.ARM.extab* .gnu.linkonce.armextab.*) } >ewram :main
     __exidx_start = .;
    ARM.exidx   : { *(.ARM.exidx* .gnu.linkonce.armexidx.*) } >ewram :main
     __exidx_end = .;

    /* Ensure the __preinit_array_start label is properly aligned.  We
       could instead move the label definition inside the section, but
       the linker would then create the section even if it turns out to
       be empty, which isn't pretty.  */
    . = ALIGN(32 / 8);
    .init_array :
    {
        PROVIDE (__preinit_array_start = .);
        PROVIDE (__bothinit_array_start = .);
        KEEP (*(.preinit_array))
        PROVIDE (__preinit_array_end = .);

        PROVIDE (__init_array_start = .);
        KEEP (*(SORT_BY_INIT_PRIORITY(.init_array.*) SORT_BY_INIT_PRIORITY(.ctors.*)))
        KEEP (*(.init_array EXCLUDE_FILE (*crtbegin.o *crtbegin?.o *crtend.o *crtend?.o ) .ctors))
        PROVIDE (__init_array_end = .);
        PROVIDE (__bothinit_array_end = .);
    } >ewram :main = 0xff
    .fini_array :
    {
        PROVIDE (__fini_array_start = .);
        KEEP (*(SORT_BY_INIT_PRIORITY(.fini_array.*) SORT_BY_INIT_PRIORITY(.dtors.*)))
        KEEP (*(.fini_array EXCLUDE_FILE (*crtbegin.o *crtbegin?.o *crtend.o *crtend?.o ) .dtors))
        /* Required by pico-exitprocs.c. */
        KEEP (*(.fini_array*))
        PROVIDE (__fini_array_end = .);
    } >ewram :main = 0xff

    .ctors :
    {
        /* gcc uses crtbegin.o to find the start of
           the constructors, so we make sure it is
           first.  Because this is a wildcard, it
           doesn't matter if the user does not
           actually link against crtbegin.o; the
           linker won't look for a file to match a
           wildcard.  The wildcard also means that it
           doesn't matter which directory crtbegin.o
           is in.  */
        KEEP (*crtbegin.o(.ctors))
        KEEP (*crtbegin?.o(.ctors))
        /* We don't want to include the .ctor section from
           the crtend.o file until after the sorted ctors.
           The .ctor section from the crtend file contains the
           end of ctors marker and it must be last */
        KEEP (*(EXCLUDE_FILE (*crtend.o *crtend?.o ) .ctors))
        KEEP (*(SORT(.ctors.*)))
        KEEP (*(.ctors))
        . = ALIGN(4);   /* REQUIRED. LD is flaky without it. */
    } >ewram :main = 0xff

    .dtors :
    {
        KEEP (*crtbegin.o(.dtors))
        KEEP (*crtbegin?.o(.dtors))
        KEEP (*(EXCLUDE_FILE (*crtend.o *crtend?.o ) .dtors))
        KEEP (*(SORT(.dtors.*)))
        KEEP (*(.dtors))
        . = ALIGN(4);   /* REQUIRED. LD is flaky without it. */
    } >ewram :main = 0xff

    .eh_frame :
    {
        KEEP (*(.eh_frame))
        . = ALIGN(4);   /* REQUIRED. LD is flaky without it. */
    } >ewram :main = 0xff

    .gcc_except_table :
    {
        *(.gcc_except_table .gcc_except_table.*)
        . = ALIGN(4);   /* REQUIRED. LD is flaky without it. */
    } >ewram :main = 0xff
    .got            : { *(.got.plt) *(.got) *(.rel.got) } >ewram :main = 0

    .ewram ALIGN(4) :
    {
        __ewram_start = ABSOLUTE(.);
        *(.ewram)
        *ewram.*(.text)
        . = ALIGN(4);   /* REQUIRED. LD is flaky without it. */
    } >ewram :main = 0xff

    .data ALIGN(2048) :   /* v148h: fixed cache sets for the initialised data (was ALIGN(4)) */
    {
        __data_start = ABSOLUTE(.);
        . = . + 592;    /* v148k: v148e cache sets */
        *gbacore/*.c.o(.data .data.*)        /* v148i: core and translator data first */
        *source/xlate.c.o(.data .data.*)
        *source/crash.c.o(.data .data.*) *source/nds_loader.c.o(.data .data.*) *source/main.c.o(.data .data.*) *source/gba_run.c.o(.data .data.*) *source/nwcode.c.o(.data .data.*) *source/net.c.o(.data .data.*) *source/clock.c.o(.data .data.*) *source/ui.c.o(.data .data.*)
        . = 0x46c;      /* T225: gba_video.c keeps its cache sets */
        *(EXCLUDE_FILE(*.twl*) .data)
        *(EXCLUDE_FILE(*.twl*) .data.*)
        *(EXCLUDE_FILE(*.twl*) .gnu.linkonce.d*)
        CONSTRUCTORS
        . = ALIGN(4);
    } >ewram :main = 0xff

    .tdata ALIGN(4) :
    {
        __tdata_start = ABSOLUTE(.);
        *(.tdata .tdata.* .gnu.linkonce.td.*)
        . = ALIGN(4);    /* REQUIRED. LD is flaky without it. */
        __tdata_end = ABSOLUTE(.);
        __data_end = . ;
    } >ewram :main = 0xff

    __tdata_size = __tdata_end - __tdata_start ;

    /* OpenDSi: hot code that runs from DSi NWRAM (WRAM-C at 0x03700000,
       cached; a main-RAM I-cache miss costs ~93 cycles, NWRAM ~40). Its
       load copy follows .data, before the BSS (crt0 clears the BSS);
       nwcode_init copies it at the start of main. */
    /* T96: the GBA IWRAM (32 KB) at the start of WRAM-C: its own MPU region (user access: LDRT / STRT), and
       host - 0x03000000 = 0x00E00000 is an ARM immediate. The code after it keeps its cache sets (+32 KB). */
    .nwiw (NOLOAD) :
    {
        __nwiw_start = ABSOLUTE(.);
        *(.nwiw)
        . = 0x8000;
    } >nwram :NONE
    ASSERT(__nwiw_start == 0x03000000, "IWRAM copy moved")

    .nwram :
    {
        __nwram_start = ABSOLUTE(.);
        /* NW_BEGIN (src/tools/hotlayout.py: do not edit by hand) */
        . = ALIGN(32); __nw_0 = .; *(.nwram.text.odsi_xl_io) . = MAX(., __nw_0 + 0xc0);
        . = ALIGN(32); __nw_1 = .; *(.nwram.text.psg_send) . = MAX(., __nw_1 + 0xc0);
        . = ALIGN(32); __nw_2 = .; *(.nwram.text.gbaa_sample) *(.nwpad2) ASSERT(. <= __nw_2 + 0x280, ".nwpad2 is too large"); . = MAX(., __nw_2 + 0x280);   /* T340 */
        . = ALIGN(32); __nw_3 = .; *(.nwram.text.on_io) . = MAX(., __nw_3 + 0xc0);
        . = ALIGN(32); __nw_4 = .; *(.nwram.text.on_frame) . = MAX(., __nw_4 + 0x80);
        . = ALIGN(32); __nw_5 = .; *(.nwram.text.stage_tiles) . = MAX(., __nw_5 + 0x340);
        . = ALIGN(32); __nw_6 = .; *(.nwram.text.gbav_present) . = MAX(., __nw_6 + 0x3c0);
        . = ALIGN(32); __nw_7 = .; *(.nwram.text.xl_pending) . = MAX(., __nw_7 + 0xe0);
        . = ALIGN(32); __nw_8 = .; *(.nwram.text.xl_site_pc) . = MAX(., __nw_8 + 0x100);
        . = ALIGN(32); __nw_9 = .; *(.nwram.text.xl_link) . = MAX(., __nw_9 + 0x100);
        . = ALIGN(32); __nw_10 = .; *(.nwram.text.xl_cpsr_changed) . = MAX(., __nw_10 + 0xa0);
        . = ALIGN(32); __nw_11 = .; *(.nwram.text.xv_save) . = MAX(., __nw_11 + 0xe0);
        . = ALIGN(32); __nw_12 = .; *(.nwram.text.xl_io_high) . = MAX(., __nw_12 + 0xc0);
        . = ALIGN(32); __nw_13 = .; *(.nwram.text.scan) . = MAX(., __nw_13 + 0xcc0);
        . = ALIGN(32); __nw_14 = .; *(.nwram.text.xv_find) . = MAX(., __nw_14 + 0x160);
        . = ALIGN(32); __nw_15 = .; *(.nwram.text.xv_miss) . = MAX(., __nw_15 + 0x2e0);
        . = ALIGN(32); __nw_16 = .; *(.nwram.text.xl_save_gate_ld) . = MAX(., __nw_16 + 0x160);
        . = ALIGN(32); __nw_17 = .; *(.nwram.text.xl_save_gate_st) . = MAX(., __nw_17 + 0x160);
        . = ALIGN(32); __nw_18 = .; *(.nwram.text.xtranslate) . = MAX(., __nw_18 + 0x31a0);
        . = ALIGN(32); __nw_19 = .; *(.nwram.text.samp_promote) . = MAX(., __nw_19 + 0x120);
        . = ALIGN(32); __nw_20 = .; *(.nwram.text.xl_save_gate) . = MAX(., __nw_20 + 0x1c0);
        . = ALIGN(32); __nw_21 = .; *(.nwram.text.gba_xl_io) *(.nwram.text.rs_irq) . = MAX(., __nw_21 + 0x8c0);
        . = ALIGN(32); __nw_22 = .; *(.nwram.text.jita_smc_sweep) . = MAX(., __nw_22 + 0xe0);
        . = ALIGN(32); __nw_23 = .; *(.nwram.text.io_notify) . = MAX(., __nw_23 + 0x120);
        . = ALIGN(32); __nw_24 = .; *(.nwram.text.lnlog_hbpal) . = MAX(., __nw_24 + 0xc0);
        . = ALIGN(32); __nw_25 = .; *(.nwram.text.lnlog_dma) . = MAX(., __nw_25 + 0x140);
        . = ALIGN(32); __nw_26 = .; *(.nwram.text.save_write8) . = MAX(., __nw_26 + 0x220);
        . = ALIGN(32); __nw_27 = .; *(.nwram.text.dma_fast) . = MAX(., __nw_27 + 0xa80);
        . = ALIGN(32); __nw_28 = .; *(.nwram.text.gba_timer_advance) . = MAX(., __nw_28 + 0x140);
        . = ALIGN(32); __nw_29 = .; *(.nwram.text.gba_obs_dist) . = MAX(., __nw_29 + 0x240);
        . = ALIGN(32); __nw_30 = .; *(.nwram.text.gba_vbl_dist) . = MAX(., __nw_30 + 0xa0);
        . = ALIGN(32); __nw_31 = .; *(.nwram.text.gba_vcnt_dist) . = MAX(., __nw_31 + 0x180);
        . = ALIGN(32); __nw_32 = .; *(.nwram.text.io_write16) *(.nwram.text.io_write16_e) . = MAX(., __nw_32 + 0xde0);
        . = ALIGN(32); __nw_33 = .; *(.nwram.text.open_bus) . = MAX(., __nw_33 + 0x220);
        . = ALIGN(32); __nw_34 = .; *(.nwram.text.open_bus16) . = MAX(., __nw_34 + 0x60);
        . = ALIGN(32); __nw_35 = .; *(.nwram.text.unmapped16) . = MAX(., __nw_35 + 0x60);
        . = ALIGN(32); __nw_36 = .; *(.nwram.text.io_read_cpu) . = MAX(., __nw_36 + 0x400);
        . = ALIGN(32); __nw_37 = .; *(.nwram.text.gba_write8) . = MAX(., __nw_37 + 0x380);
        . = ALIGN(32); __nw_38 = .; *(.nwram.text.cond_ok) . = MAX(., __nw_38 + 0x60);
        . = ALIGN(32); __nw_39 = .; *(.nwram.text.set_nz) . = MAX(., __nw_39 + 0x80);
        . = ALIGN(32); __nw_40 = .; *(.nwram.text.pc_valid) . = MAX(., __nw_40 + 0x80);
        . = ALIGN(32); __nw_41 = .; *(.nwram.text.rd32) . = MAX(., __nw_41 + 0x100);
        . = ALIGN(32); __nw_42 = .; *(.nwram.text.wr32) . = MAX(., __nw_42 + 0xc0);
        . = ALIGN(32); __nw_43 = .; *(.nwram.text.wr8) . = MAX(., __nw_43 + 0xc0);
        . = ALIGN(32); __nw_44 = .; *(.nwram.text.rd8) . = MAX(., __nw_44 + 0x80);
        . = ALIGN(32); __nw_45 = .; *(.nwram.text.wr16) . = MAX(., __nw_45 + 0xc0);
        . = ALIGN(32); __nw_46 = .; *(.nwram.text.rd16) . = MAX(., __nw_46 + 0x100);
        . = ALIGN(32); __nw_47 = .; *(.nwram.text.spin_vcount) *(.nwram.text.xl_timer_ctl) . = MAX(., __nw_47 + 0x600);
        . = ALIGN(32); __nw_48 = .; *(.nwram.text.spin_check)
        /* Place the HBlank handler in the unused tail of this slot. */
        *(.nwram.text.dma_line_run)
        . = ALIGN(32); *(.nwram.text.rs_ldt)     /* T224 */
        ASSERT(. <= __nw_48 + 0x1760, "HBlank handler exceeds spare space after spin_check");
        . = MAX(., __nw_48 + 0x1760);
        . = ALIGN(32); __nw_49 = .; *(.nwram.text.run_arm) . = MAX(., __nw_49 + 0x2880);
        . = ALIGN(32); __nw_50 = .; *(.nwram.text.gba_msr_cpsr) . = MAX(., __nw_50 + 0xc0);
        . = ALIGN(32); __nw_51 = .; *(.nwram.text.sub_flags) . = MAX(., __nw_51 + 0x80);
        . = ALIGN(32); __nw_52 = .; *(.nwram.text.gba_m4a_at) . = MAX(., __nw_52 + 0x280);
        /* NW_END */
        *(EXCLUDE_FILE(*gbacore/gba_cpu.c.o *gbacore/gba_m4a.c.o) .nwram EXCLUDE_FILE(*gbacore/gba_cpu.c.o *gbacore/gba_m4a.c.o) .nwram.*)
        *gbacore/gba_cpu.c.o(.nwram.text.bios_irq_hle)
        *(.nwpad)                   /* T330: 1,228 bytes that only held an address (irq_hle_pad) */
        ASSERT(. <= __nw_52 + 0x138c, ".nwpad is too large");
        . = MAX(., __nw_52 + 0x138c);
        *(.nwram .nwram.*)
        . = . + 0x50;               /* T245: one more long jump; T236: 12 fewer long jumps behind this section: .nwtail and the tier keep their addresses */
        . = ALIGN(32);              /* .nwtail (32-byte aligned) starts here: same distance in both copies */
    } >nwram AT>ewram :nwram = 0xff
    /* v144: new or grown cold NWRAM code after .nwram and its call stubs:
       the hot code and the stubs keep their addresses. One copy (nwcode.c):
       its load copy follows .nwram's at the same distance (ASSERT below). */
    .nwtail :
    {
        __nwtail_start = .;
        *source/xl_io.s.o(.nwtail)
        *source/gba_video.c.o(.nwtail)
        *(.nwtail0) *(.nwtail01) *(.nwtail02)                 /* T235: in the space before xlate.c's part */
        /* T70: the line-table builders at most the v152/T66 span (ln_build_old + ln_build):
           the cold NWRAM code after them (xl_has, dma_disp, ...) keeps its address. */
        . = MAX(., __nwtail_start + 0x1260);
        *source/xlate.c.o(.nwtail)
        *gbacore/gba_state.c.o(.nwtail)
        *gbacore/gba_mem.c.o(.nwtail)
        /* T70: the code after dma_disp (gba_mem.c state getters, gba_cpu.c, gba_bios.c, stubs) at
           its v152/T66 address (dma_disp is 0xc smaller). */
        . = MAX(., __nwtail_start + 0x1d20);
        . = MAX(., __nwtail_start + 0x1ec0);    /* T211: odsi_memcmp at its T210 address (P1) */
        *gbacore/gba_mem.c.o(.nwtail.st)
        *(.nwtail)
        . = ALIGN(4);
        /* T70: at least the v152/T66 size: .nwbss (dispatch tables, IWRAM copy) keeps its address
           when .nwtail code shrinks (cache sets; gate est). */
        . = MAX(., __nwtail_start + 0x1f30);
        *source/nwcode.c.o(.nwtail2)
        *source/gba_video.c.o(.nwtail2)
        . = MAX(., __nwtail_start + 0x2468);    /* T221: xl_dyn_fill at its T220 address */
        *(.nwtail2)
        /* T211: the hot code after a function that got smaller stays at its T210 address (I-cache sets) */
        . = MAX(., __nwtail_start + 0x2c00);    /* gbaa_run */
        *source/gba_audio.c.o(.nwtail3)
        *source/gba_video.c.o(.nwtail3)
        *(.nwtail5)                             /* T241: 228 free bytes here */
        . = MAX(., __nwtail_start + 0x3e00);    /* rs_sth */
        *(.nwtail3)
        *gbacore/gba_mem.c.o(.nwtail4)
        . = MAX(., __nwtail_start + 0x8ac0);    /* T243: dma_run got 264 bytes smaller; gba_cpu.c's part (gba_run) stays. 280 bytes free here */
        *(.nwtail4)                 /* T110: later additions: the hot code above keeps its addresses */
        /* T107: hot functions that were in main RAM; + 4 KB: the later tables keep their cache sets */
        . = MAX(., __nwtail_start + 0xa6a0);   /* T146: + 12 KB (.nwtail4) */
        __nwram_end = ABSOLUTE(.);
    } >nwram AT>ewram :nwram = 0xff
    /* v150g: hot zero-init GBA/translator tables in NWRAM (cached; D-fill ~25 cycles vs ~80 in main RAM).
       Zeroed by nwcode_init after the NWRAM mapping. The translation tier starts after it (__nwfree). */
    .nwbss (NOLOAD) :
    {
        . = ALIGN(32);
        __nwbss_start = ABSOLUTE(.);
        *(.nwbss .nwbss.*)
        . = ALIGN(32);
        __xlink_start = ABSOLUTE(.);
        *(.xlink_text)
        /* T72d: DEV has no stub area (xlate.c ODSI_DEV); its NWRAM code already ends past 0371e000. */
        ASSERT(ABSOLUTE(.) == __xlink_start || ABSOLUTE(.) <= 0x03027000, "Cross-state stubs move translated tier");
        . = ALIGN(32);
        *(.nwend)                   /* T95: EWRAM page marks (the tier starts 4 KB later) */
        . = ALIGN(32);
        *(.nwrec)                   /* T211: lrec, dma_latch */
        . = ALIGN(32);
        *(.nwz)                     /* T239: after all: nothing moves */
        . = ALIGN(32);
        __nwbss_end = ABSOLUTE(.);
    } >nwram :NONE
    /* T345: code behind the tables: nothing before it moves. nwx_init (xlate.c) copies it. The tier starts at the next 2 KB (a cache way). */
    .nwx :
    {
        . = ALIGN(32);
        __nwx_start = ABSOLUTE(.);
        *(.nwx)
        . = ALIGN(32);
        __nwx_end = ABSOLUTE(.);
        __nwfree = ABSOLUTE(.);
    } >nwram AT>ewram :nwx = 0xff
    __nwx_lma = LOADADDR(.nwx);
    __nwram_lma = LOADADDR(.nwram);
    ASSERT(LOADADDR(.nwtail) - LOADADDR(.nwram) == ADDR(.nwtail) - ADDR(.nwram), "OpenDSi: .nwtail load copy not contiguous with .nwram")

    .tbss :
    {
         __tbss_start = ABSOLUTE(.);
        *(.tbss .tbss.* .gnu.linkonce.tb.*)
        *(.tcommon)
        . = ALIGN(4);    /* REQUIRED. LD is flaky without it. */
         __tbss_end = ABSOLUTE(.);
    } >ewram :main = 0

    __tbss_size = __tbss_end - __tbss_start ;

    /* OpenDSi v142: the BSS on a 4 KB boundary. The .nwram load copy is
       before it: without this, each change of NWRAM code size moved all hot
       data (dispatch tables, page generations), and with it the D-cache
       conflicts (FE6 -1.2 % from +0x528 bytes of code, v139 -> v142). */
    __bss_vma = ALIGN(0x1000) ;

    .dtcm __dtcm_data_start :
    {
        __dtcm_lma = LOADADDR(.dtcm);
        *(.dtcm)
        *(.dtcm.*)
        . = ALIGN(4);
        __dtcm_end = ABSOLUTE(.);
    } >dtcm AT>ewram :dtcm = 0xff

    .itcm :
    {
        __itcm_lma = LOADADDR(.itcm);
        __itcm_start = ABSOLUTE(.);

        /* Vectors must be placed at the beginning of ITCM. */
        KEEP(*(.vectors .vectors.*))

        *(.itcm)
        *(.itcm.*)
        *.itcm*(.text .stub .text.*)
        . = ALIGN(4);
        __itcm_end = ABSOLUTE(.);
    } >itcm AT>ewram :itcm = 0xff

    .sbss __dtcm_end (NOLOAD): 
    {
        __sbss_start = ABSOLUTE(.);
        __sbss_start__ = ABSOLUTE(.);
        KEEP(*(.sbssend))         /* T95: IWRAM page marks; T103: negative offsets from gba_core too */
        KEEP(*(.sbss.ven_target)) /* 256 B, addressable as negative offsets from gba_core */
        KEEP(*(.sbss.gbacore))    /* v150a: 256-byte aligned, xlate.c rm_ok rule */
        *(.sbss)
        *(.sbss.*)
        . = ALIGN(4);    /* REQUIRED. LD is flaky without it. */
        __sbss_end = ABSOLUTE(.);
    } >dtcm :NONE

    .bss __bss_vma (NOLOAD): 
    {
        __bss_start = ABSOLUTE(.);
        __bss_start__ = ABSOLUTE(.);
        . = . + 1280;   /* v148k: core BSS on the v148e cache sets (bss start mod 4 KB is fixed) */
        *gbacore/*.c.o(.bss .bss.*)          /* v148h: core and translator BSS first: */
        *source/xlate.c.o(.bss .bss.*)       /* frontend variables cannot move their cache sets */
        *(EXCLUDE_FILE(*.twl*) .dynbss)
        *(EXCLUDE_FILE(*.twl*) .gnu.linkonce.b*)
        *source/crash.c.o(.bss .bss.*) *source/telemetry.c.o(.bss .bss.*) *source/clock.c.o(.bss .bss.*) *source/nds_loader.c.o(.bss .bss.*) *source/main.c.o(.bss .bss.*) *source/gba_run.c.o(.bss .bss.*) *source/nwcode.c.o(.bss .bss.*) *source/net.c.o(.bss .bss.*) *source/update.c.o(.bss .bss.*)
        *source/ui.c.o(.bss.bg_top .bss.bg_bot .bss.bot_buf .bss.ent* .bss.fav* .bss.rec* .bss.bdir)
        . = 0x9a47c;    /* T225: gba_video.c keeps its cache sets */
        *(EXCLUDE_FILE(*.twl*) .bss*)
        *(EXCLUDE_FILE(*.twl*) COMMON)
        *(.bzz)                     /* T239: dtab_b */
        . = ALIGN(4);    /* REQUIRED. LD is flaky without it. */
        __bss_end__ = ABSOLUTE(.);
    } >ewram :NONE

    .noinit (NOLOAD):
    {
        __noinit_start = ABSOLUTE(.);
        *(EXCLUDE_FILE(*.twl*) .noinit)
        *(EXCLUDE_FILE(*.twl*) .noinit.*)
        *(EXCLUDE_FILE(*.twl*) .gnu.linkonce.n.*)
        . = ALIGN(4);    /* REQUIRED. LD is flaky without it. */
        __noinit_end = ABSOLUTE(.);
    } >ewram :NONE

    /* Space reserved for the thread local storage of main() */
    .tls ALIGN(4) (NOLOAD) :
    {
        __tls_start = ABSOLUTE(.);
        . = . + __tdata_size + __tbss_size;
        . = ALIGN(4);
         __tls_end = ABSOLUTE(.);
        __end__ = ABSOLUTE(.);
    } >ewram :NONE

    __tls_size = __tls_end - __tls_start ;

    .twl __end__ : AT(MAX(0x2400000,__end__))
    {
        __arm9i_lma__ = LOADADDR(.twl);
        __arm9i_start__ = ABSOLUTE(.);
        *(.twl)
        *(.twl.text .twl.text.*)
        *(.twl.rodata .twl.rodata.*)
        *(.twl.data .twl.data.*)
        . = ALIGN(32);
        *(.twlz.text)      /* T350: later code, behind everything that has a place */
        *.twl*(.text .stub .text.* .gnu.linkonce.t.*)
        *.twl*(.rodata)
        *.twl*(.roda)
        *.twl*(.rodata.*)
        *.twl*(.data)
        *.twl*(.data.*)
        *.twl*(.gnu.linkonce.d*)
        . = ALIGN(4);
        __arm9i_end__ = ABSOLUTE(.);
    } :twl

    .twl_bss __arm9i_end__ (NOLOAD):
    {
        __twl_bss_start__ = ABSOLUTE(.);
        *(.twl_bss .twl_bss.*)
        *(.twl.bss .twl.bss.*)
        *.twl*(.dynbss)
        *.twl*(.gnu.linkonce.b*)
        *.twl*(.bss*)
        *.twl*(COMMON)
        . = ALIGN(4);
        __twl_bss_end__ = ABSOLUTE(.);
    } :NONE

    .twl_noinit __twl_bss_end__ (NOLOAD):
    {
        __twl_noinit_start__ = ABSOLUTE(.);
        *(.twl_noinit .twl_noinit.*)
        *(.twl.noinit .twl.noinit.*)
        *.twl*(.noinit)
        *.twl*(.noinit.*)
        *.twl*(.gnu.linkonce.n.*)
        . = ALIGN(4);
        __twl_noinit_end__ = ABSOLUTE(.);
        __twl_end__ = ABSOLUTE(.);
    } :NONE

    HIDDEN(__itcm_size = __itcm_end - __itcm_start);
    HIDDEN(__dtcm_size = __dtcm_end - __dtcm_data_start);
    HIDDEN(__arm9i_size__ = __arm9i_end__ - __arm9i_start__);
    HIDDEN(__bss_size__ = __bss_end__ - __bss_start__);
    HIDDEN(__sbss_size = __sbss_end - __sbss_start);
    HIDDEN(__twl_bss_size__ = __twl_bss_end__ - __twl_bss_start__);

    /* Stabs debugging sections.  */
    .stab          0 : { *(.stab) }
    .stabstr       0 : { *(.stabstr) }
    .stab.excl     0 : { *(.stab.excl) }
    .stab.exclstr  0 : { *(.stab.exclstr) }
    .stab.index    0 : { *(.stab.index) }
    .stab.indexstr 0 : { *(.stab.indexstr) }
    .comment 0 (INFO) : { *(.comment); LINKER_VERSION; }
    .gnu.build.attributes : { *(.gnu.build.attributes .gnu.build.attributes.*) }
    /* DWARF debug sections.
       Symbols in the DWARF debugging sections are relative to the beginning
       of the section so we begin them at 0.  */
    /* DWARF 1.  */
    .debug          0 : { *(.debug) }
    .line           0 : { *(.line) }
    /* GNU DWARF 1 extensions.  */
    .debug_srcinfo  0 : { *(.debug_srcinfo) }
    .debug_sfnames  0 : { *(.debug_sfnames) }
    /* DWARF 1.1 and DWARF 2.  */
    .debug_aranges  0 : { *(.debug_aranges) }
    .debug_pubnames 0 : { *(.debug_pubnames) }
    /* DWARF 2.  */
    .debug_info     0 : { *(.debug_info .gnu.linkonce.wi.*) }
    .debug_abbrev   0 : { *(.debug_abbrev) }
    .debug_line     0 : { *(.debug_line .debug_line.* .debug_line_end) }
    .debug_frame    0 : { *(.debug_frame) }
    .debug_str      0 : { *(.debug_str) }
    .debug_loc      0 : { *(.debug_loc) }
    .debug_macinfo  0 : { *(.debug_macinfo) }
    /* SGI/MIPS DWARF 2 extensions.  */
    .debug_weaknames 0 : { *(.debug_weaknames) }
    .debug_funcnames 0 : { *(.debug_funcnames) }
    .debug_typenames 0 : { *(.debug_typenames) }
    .debug_varnames  0 : { *(.debug_varnames) }
    /* DWARF 3.  */
    .debug_pubtypes 0 : { *(.debug_pubtypes) }
    .debug_ranges   0 : { *(.debug_ranges) }
    /* DWARF 5.  */
    .debug_addr     0 : { *(.debug_addr) }
    .debug_line_str 0 : { *(.debug_line_str) }
    .debug_loclists 0 : { *(.debug_loclists) }
    .debug_macro    0 : { *(.debug_macro) }
    .debug_names    0 : { *(.debug_names) }
    .debug_rnglists 0 : { *(.debug_rnglists) }
    .debug_str_offsets 0 : { *(.debug_str_offsets) }
    .debug_sup      0 : { *(.debug_sup) }
    .ARM.attributes 0 : { KEEP (*(.ARM.attributes)) KEEP (*(.gnu.attributes)) }
    .note.gnu.arm.ident 0 : { KEEP (*(.note.gnu.arm.ident)) }
    /DISCARD/ : { *(.note.GNU-stack) *(.gnu_debuglink) *(.gnu.lto_*) }
}

ASSERT(__sbss_end <= __dtcm_data_top, "DTCM data overflow; increase __dtcm_data_size or move data out of DTCM");
