SECTIONS { .text : { *(.text.0) *(.text*) *(.rodata*) *(.data*) *(.bss*) *(COMMON) BYTE(0) . = ALIGN(4); } /DISCARD/ : { *(.ARM.*) *(.comment*) *(.note*) } }
