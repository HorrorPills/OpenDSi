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
        . = ALIGN(32); __hm_15 = .; *(.text.xl_timer_ctl) . = MAX(., __hm_15 + 0x180);
        . = ALIGN(32); __hm_16 = .; *(.text.reach) . = MAX(., __hm_16 + 0xe0);
        . = ALIGN(32); __hm_17 = .; *(.text.cart_read16) . = MAX(., __hm_17 + 0xc0);
        . = ALIGN(32); __hm_18 = .; *(.text.plain_span) . = MAX(., __hm_18 + 0x160);
        . = ALIGN(32); __hm_19 = .; *(.text.do_swi) . = MAX(., __hm_19 + 0x120);
        . = ALIGN(32); __hm_20 = .; *(.text.rot_read32) . = MAX(., __hm_20 + 0x100);
        . = ALIGN(32); __hm_21 = .; *(.text.lz77) . = MAX(., __hm_21 + 0x320);
        . = ALIGN(32); __hm_22 = .; *(.text.gba_hle_swi) . = MAX(., __hm_22 + 0xe20);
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
        *(EXCLUDE_FILE(*.itcm* *.twl*) .text)
        *(EXCLUDE_FILE(*.itcm* *.twl*) .stub)
        *(EXCLUDE_FILE(*.itcm* *.twl*) .text.*)
        /* .gnu.warning sections are handled specially by elf32.em.  */
        *(EXCLUDE_FILE(*.twl*) .gnu.warning)
        *(EXCLUDE_FILE(*.twl*) .gnu.linkonce.t*)
        *(.glue_7)
        *(.glue_7t)
        . = ALIGN(4);  /* REQUIRED. LD is flaky without it. */
        /* OpenDSi v144: cold main-RAM code (GBA_COLD: tests, savestates) in a
           fixed 4 KB area at the end: new cold code does not move the hot code
           before it, and all after it moves by exactly 4 KB (same cache sets). */
        __cold_start = .;
        *(.coldtail)
        . = ALIGN(4);
        __cold_end = .;
        . = __cold_start + 0x1000;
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
        . = . + 1136;   /* v148k: core tables on the v148e cache sets (A/B: v148h placement -1 %) */
        __rodata_hot = ABSOLUTE(.);
        *gbacore/*.c.o(.rodata .rodata.*)
        *source/xlate.c.o(.rodata .rodata.*)
        *(EXCLUDE_FILE(*.twl*) .rodata)
        *all.rodata*(*)
        *(EXCLUDE_FILE(*.twl*) .roda)
        *(EXCLUDE_FILE(*.twl*) .rodata.*)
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
    .nwram :
    {
        __nwram_start = ABSOLUTE(.);
        /* NW_BEGIN (src/tools/hotlayout.py: do not edit by hand) */
        . = ALIGN(32); __nw_0 = .; *(.nwram.text.odsi_xl_io) . = MAX(., __nw_0 + 0xc0);
        . = ALIGN(32); __nw_1 = .; *(.nwram.text.psg_send) . = MAX(., __nw_1 + 0xc0);
        . = ALIGN(32); __nw_2 = .; *(.nwram.text.gbaa_sample) . = MAX(., __nw_2 + 0x280);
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
        . = ALIGN(32); __nw_13 = .; *(.nwram.text.scan) . = MAX(., __nw_13 + 0xc40);
        . = ALIGN(32); __nw_14 = .; *(.nwram.text.xv_find) . = MAX(., __nw_14 + 0x160);
        . = ALIGN(32); __nw_15 = .; *(.nwram.text.xv_miss) . = MAX(., __nw_15 + 0x2e0);
        . = ALIGN(32); __nw_16 = .; *(.nwram.text.xl_save_gate_ld) . = MAX(., __nw_16 + 0x160);
        . = ALIGN(32); __nw_17 = .; *(.nwram.text.xl_save_gate_st) . = MAX(., __nw_17 + 0x160);
        . = ALIGN(32); __nw_18 = .; *(.nwram.text.xtranslate) . = MAX(., __nw_18 + 0x2fc0);
        . = ALIGN(32); __nw_19 = .; *(.nwram.text.samp_promote) . = MAX(., __nw_19 + 0x120);
        . = ALIGN(32); __nw_20 = .; *(.nwram.text.xl_save_gate) . = MAX(., __nw_20 + 0x1c0);
        . = ALIGN(32); __nw_21 = .; *(.nwram.text.gba_xl_io) . = MAX(., __nw_21 + 0x8c0);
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
        . = ALIGN(32); __nw_32 = .; *(.nwram.text.io_write16) . = MAX(., __nw_32 + 0x980);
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
        . = ALIGN(32); __nw_47 = .; *(.nwram.text.spin_vcount) . = MAX(., __nw_47 + 0x600);
        . = ALIGN(32); __nw_48 = .; *(.nwram.text.spin_check) . = MAX(., __nw_48 + 0x1760);
        . = ALIGN(32); __nw_49 = .; *(.nwram.text.run_arm) . = MAX(., __nw_49 + 0x2880);
        . = ALIGN(32); __nw_50 = .; *(.nwram.text.gba_msr_cpsr) . = MAX(., __nw_50 + 0xc0);
        . = ALIGN(32); __nw_51 = .; *(.nwram.text.sub_flags) . = MAX(., __nw_51 + 0x80);
        . = ALIGN(32); __nw_52 = .; *(.nwram.text.gba_m4a_at) . = MAX(., __nw_52 + 0x280);
        /* NW_END */
        *(.nwram .nwram.*)
        . = ALIGN(32);              /* .nwtail (32-byte aligned) starts here: same distance in both copies */
    } >nwram AT>ewram :nwram = 0xff
    /* v144: new or grown cold NWRAM code after .nwram and its call stubs:
       the hot code and the stubs keep their addresses. One copy (nwcode.c):
       its load copy follows .nwram's at the same distance (ASSERT below). */
    .nwtail :
    {
        *(.nwtail)
        . = ALIGN(4);
        __nwram_end = ABSOLUTE(.);
    } >nwram AT>ewram :nwram = 0xff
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
        *(EXCLUDE_FILE(*.twl*) .bss*)
        *(EXCLUDE_FILE(*.twl*) COMMON)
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
