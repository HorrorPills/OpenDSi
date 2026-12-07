@ OpenDSi stress ROM: entry, header, IRQ handler (own code).
    .syntax unified
    .section .header, "ax", %progbits
    .arm
    .global _start
_start:
    b       reset
    .fill   156, 1, 0               @ 0x04-0x9F: logo area (not checked by the cores)
    .ascii  "ODSI STRESS "          @ 0xA0 title
    .ascii  "ODST"                  @ 0xAC game code
    .ascii  "01"                    @ 0xB0 maker
    .byte   0x96, 0, 0              @ 0xB2 fixed value, unit, device
    .fill   7, 1, 0                 @ 0xB5 reserved
    .byte   0                       @ 0xBC version
    .byte   0                       @ 0xBD complement (build.sh)
    .hword  0                       @ 0xBE reserved
    .ascii  "FLASH1M_V103"          @ save type tag (the core detects 128 KB Flash)
    .align  2
reset:
    mov     r0, #0x12               @ IRQ mode
    msr     cpsr_c, r0
    ldr     sp, =0x03007FA0
    mov     r0, #0x1F               @ system mode
    msr     cpsr_c, r0
    ldr     sp, =0x03007F00
    ldr     r0, =__iwram_lma        @ copy IWRAM code
    ldr     r1, =__iwram_start
    ldr     r2, =__iwram_end
1:  cmp     r1, r2
    ldrlo   r3, [r0], #4
    strlo   r3, [r1], #4
    blo     1b
    ldr     r0, =__data_lma         @ copy data
    ldr     r1, =__data_start
    ldr     r2, =__data_end
1:  cmp     r1, r2
    ldrlo   r3, [r0], #4
    strlo   r3, [r1], #4
    blo     1b
    mov     r3, #0
    ldr     r1, =__bss_start        @ clear bss (IWRAM)
    ldr     r2, =__bss_end
1:  cmp     r1, r2
    strlo   r3, [r1], #4
    blo     1b
    ldr     r1, =__ewram_bss_start  @ clear EWRAM bss
    ldr     r2, =__ewram_bss_end
1:  cmp     r1, r2
    strlo   r3, [r1], #4
    blo     1b
    ldr     r0, =irq_main
    ldr     r1, =0x03007FFC
    str     r0, [r1]
    ldr     r0, =main
    mov     lr, pc
    bx      r0
2:  b       2b

@ IRQ handler in the usual decomp style: IE & IF ack, BIOS flags for
@ IntrWait, system mode for the C handler, IME saved and restored.
    .section .iwram.irq, "ax", %progbits
    .arm
    .global irq_main
irq_main:
    mov     r3, #0x04000000
    add     r3, r3, #0x200
    ldr     r2, [r3]                @ IE | IF << 16
    ldrh    r1, [r3, #8]            @ IME
    mrs     r0, spsr
    stmfd   sp!, {r0-r3, lr}
    mov     r0, #0
    strh    r0, [r3, #8]            @ IME = 0
    and     r0, r2, r2, lsr #16     @ IE & IF
    strh    r0, [r3, #2]            @ acknowledge
    ldr     r2, =0x03007FF8         @ BIOS IntrWait flags
    ldrh    r1, [r2]
    orr     r1, r1, r0
    strh    r1, [r2]
    mrs     r3, cpsr                @ system mode
    bic     r3, r3, #0xDF
    orr     r3, r3, #0x1F
    msr     cpsr_fc, r3
    stmfd   sp!, {lr}
    ldr     r1, =irq_c
    mov     lr, pc
    bx      r1
    ldmfd   sp!, {lr}
    mrs     r3, cpsr                @ back to IRQ mode, IRQs off
    bic     r3, r3, #0xDF
    orr     r3, r3, #0x92
    msr     cpsr_fc, r3
    ldmfd   sp!, {r0-r3, lr}
    strh    r1, [r3, #8]            @ IME as it was
    msr     spsr_fc, r0
    bx      lr
    .pool
