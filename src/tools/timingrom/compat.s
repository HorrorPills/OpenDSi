@ OpenDSi compatibility test ROM (clean-room): serial EEPROM saves (both
@ address widths, DMA3), BIOS difference filters (SWI 0x16-0x18) and a BIOS
@ sound-driver call (no-op). Results at IWRAM 0x03000000: EEPROM bytes
@ (8 + 8), filter outputs (8 + 8 + 16), marker 0x600DF00D at 0x03000030.
@ Build: ./build_compat.sh   Mac reference: gbaprobe STATE_HASH (3 frames+).
    .syntax unified
    .section .text
    .global _start
    .arm
_start:
    b       reset
    .space  0xC0 - 4

    .macro dma3 src, dst, count
    ldr     r0, =\src
    str     r0, [r10]
    ldr     r0, =\dst
    str     r0, [r10, #4]
    ldr     r0, =0x80000000 | \count
    str     r0, [r10, #8]
    .endm
    .macro waitrdy
1:  ldrh    r0, [r9]
    tst     r0, #1
    beq     1b
    .endm

reset:
    ldr     r10, =0x040000D4        @ DMA3
    ldr     r9, =0x0D000000
    dma3    w6, 0x0D000000, 73      @ 6-bit address 3
    waitrdy
    dma3    r6, 0x0D000000, 9
    dma3    0x0D000000, 0x02000000, 68
    ldr     r1, =0x02000008         @ after the 4 ignored bits
    ldr     r2, =0x03000000
    bl      decode
    dma3    w14, 0x0D000000, 81     @ 14-bit address 0x123
    waitrdy
    dma3    r14, 0x0D000000, 17
    dma3    0x0D000000, 0x02000100, 68
    ldr     r1, =0x02000108
    ldr     r2, =0x03000008
    bl      decode
    ldr     r0, =src8
    ldr     r1, =0x02000200
    swi     0x160000                @ Diff8 -> WRAM
    ldr     r0, =src8
    ldr     r1, =0x06000000
    swi     0x170000                @ Diff8 -> VRAM
    ldr     r0, =src16
    ldr     r1, =0x02000300
    swi     0x180000                @ Diff16
    swi     0x1A0000                @ sound driver init: carries on
    ldr     r2, =0x03000010
    ldr     r0, =0x02000200
    ldmia   r0, {r3, r4}
    stmia   r2!, {r3, r4}
    ldr     r0, =0x06000000
    ldmia   r0, {r3, r4}
    stmia   r2!, {r3, r4}
    ldr     r0, =0x02000300
    ldmia   r0, {r3-r6}
    stmia   r2!, {r3-r6}
    ldr     r3, =0x600DF00D
    str     r3, [r2]
    b       .

decode:                             @ r1: 64 halfword bits, r2: 8 bytes out
    mov     r3, #8
2:  mov     r4, #0
    mov     r5, #8
3:  ldrh    r6, [r1], #2
    and     r6, r6, #1
    orr     r4, r6, r4, lsl #1
    subs    r5, r5, #1
    bne     3b
    strb    r4, [r2], #1
    subs    r3, r3, #1
    bne     2b
    bx      lr
    .ltorg
    .ascii  "EEPROM_V124\0"
    .align  2
src8:   .word (8 << 8) | 0x81
        .byte 10, 1, 1, 1, 1, 1, 1, 250
src16:  .word (16 << 8) | 0x82
        .hword 0x1000, 1, 2, 3, 4, 5, 6, 0xFFFF
w6: .hword 1,0,0,0,0,0,1,1,0,0,0,0,0,0,0,1,0,0,1,0,0,0,1,1,0,1,0,0,0,1,0,1,0,1,1,0,0,1,1,1,1,0,0,0,1,0,0,1,1,0,1,0,1,0,1,1,1,1,0,0,1,1,0,1,1,1,1,0,1,1,1,1,0
r6: .hword 1,1,0,0,0,0,1,1,0
w14: .hword 1,0,0,0,0,0,0,1,0,0,1,0,0,0,1,1,1,1,0,1,1,1,1,0,1,0,1,0,1,1,0,1,1,0,1,1,1,1,1,0,1,1,1,0,1,1,1,1,0,0,0,0,0,0,0,0,1,1,1,1,1,1,1,1,0,1,0,1,1,0,1,0,1,0,1,0,0,1,0,1,0
r14: .hword 1,1,0,0,0,0,0,1,0,0,1,0,0,0,1,1,0
