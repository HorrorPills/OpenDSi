@ OpenDSi ARM7 boot stub. Clean-room code.
@ Position independent. ARM7 copies it to VRAM (0x06000000) and calls it.
@ r0 = mailbox address (odsi_mbox_t). Offsets match odsi_shared.h.
    .syntax unified
    .arm
    .section .rodata.boot7, "a"
    .align 2
    .global boot7_stub_start
    .global boot7_stub_end

    .equ MB_STATE,     84
    .equ MB_SRC,       88
    .equ MB_DST,       92
    .equ MB_LEN,       96
    .equ MB_ENTRY,    100
    .equ MB_ISRC,     104
    .equ MB_IDST,     108
    .equ MB_ILEN,     112

boot7_stub_start:
    msr   cpsr_c, #0xDF          @ system mode, IRQ+FIQ off
    mov   r12, #0x04000000
    mov   r1, #0
    str   r1, [r12, #0x208]      @ IME = 0
    str   r1, [r12, #0x210]      @ IE = 0
    mvn   r2, #0
    str   r2, [r12, #0x214]      @ IF = clear all
    str   r1, [r12, #0xB8]       @ DMA0 CNT = 0
    str   r1, [r12, #0xC4]       @ DMA1 CNT = 0
    str   r1, [r12, #0xD0]       @ DMA2 CNT = 0
    str   r1, [r12, #0xDC]       @ DMA3 CNT = 0
    str   r1, [r12, #0x100]      @ TM0
    str   r1, [r12, #0x104]      @ TM1
    str   r1, [r12, #0x108]      @ TM2
    str   r1, [r12, #0x10C]      @ TM3
    add   r3, r12, #0x500
    strh  r1, [r3]               @ SOUNDCNT = 0

    mov   r1, #1                 @ BOOT7_IN_STUB
    str   r1, [r0, #MB_STATE]
0:  ldr   r1, [r0, #MB_STATE]    @ wait for BOOT9_IN_STUB
    cmp   r1, #4
    bne   0b

    ldr   r1, [r0, #MB_SRC]
    ldr   r2, [r0, #MB_DST]
    ldr   r3, [r0, #MB_LEN]
1:  cmp   r3, #0
    ble   2f
    ldr   r4, [r1], #4
    str   r4, [r2], #4
    subs  r3, r3, #4
    b     1b
2:
    ldr   r1, [r0, #MB_ISRC]
    ldr   r2, [r0, #MB_IDST]
    ldr   r3, [r0, #MB_ILEN]
3:  cmp   r3, #0
    ble   4f
    ldr   r4, [r1], #4
    str   r4, [r2], #4
    subs  r3, r3, #4
    b     3b
4:
    mov   r1, #2                 @ BOOT7_COPIED
    str   r1, [r0, #MB_STATE]
5:  ldr   r1, [r0, #MB_STATE]    @ wait for BOOT9_GO
    cmp   r1, #3
    bne   5b

    mov   r1, #0
    add   r3, r12, #0x180
    strh  r1, [r3]               @ IPCSYNC = 0
    ldr   r1, [r0, #MB_ENTRY]
    mov   r0, #0
    mov   r2, #0
    mov   r3, #0
    mov   r4, #0
    bx    r1
    .ltorg
boot7_stub_end:
