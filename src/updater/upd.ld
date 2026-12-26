/* The updater module: the address of upd_main first; no writable data. */
SECTIONS
{
    . = BASE;
    .text : { LONG(upd_main + 1) /* +1: Thumb code */ *(.text .text.*) *(.rodata .rodata.*) . = ALIGN(4); }
    .bad : { *(.data .data.* .bss .bss.* COMMON) }
    ASSERT(SIZEOF(.bad) == 0, "the module must have no writable data")
    /DISCARD/ : { *(.ARM.*) *(.comment) *(.note*) *(.eh_frame*) }
}
