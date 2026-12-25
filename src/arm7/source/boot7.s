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
    .equ MB_MBK,      152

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
    ldr   r1, [r0, #MB_MBK]      @ 2: a DS card game: the DS hardware (no new shared WRAM, DS BIOS, no DSi DMA/sound/IRQ changes)
    cmp   r1, #2
    bne   6f
    mov   r1, #0
    str   r1, [r12, #0x218]      @ IE2 = 0: the SD interrupt of our own driver (a DS game does not know it: endless interrupts)
    mvn   r2, #0
    str   r2, [r12, #0x21C]      @ IF2 = clear all
    strh  r1, [r12, #4]          @ DISPSTAT: no VBlank interrupt of ours (it would wait in IF for the game)
    add   r3, r12, #0x130
    strh  r1, [r3, #2]           @ KEYCNT
    mov   r2, #0x400
7:  str   r1, [r12, r2]          @ sound channels off
    add   r2, r2, #0x10
    cmp   r2, #0x500
    bne   7b
    mvn   r2, #0
    str   r2, [r12, #0x214]      @ IF = clear all
    add   r3, r12, #0x4000
    str   r1, [r3, #0x54]        @ MBK6, MBK7: no windows
    str   r1, [r3, #0x58]
    ldr   r2, =0x07080700        @ MBK8: 32 KB of WRAM-C at 03700000h, where no DS game looks: the card engine
    str   r2, [r3, #0x5C]
    ldr   r2, =0x02FA0000
    ldr   r4, =0x03700000
    add   r5, r2, #0x4000
8:  ldr   r6, [r2], #4
    str   r6, [r4], #4
    cmp   r2, r5
    bne   8b
    ldr   r1, [r3, #0x08]        @ SCFG_EXT7
    ldr   r2, =0x00013F87
    bic   r1, r1, r2
    str   r1, [r3, #0x08]
    ldr   r1, =0x0303
    strh  r1, [r3]               @ SCFG_ROM: DS BIOS on both CPUs
    ldr   r2, =0x0370000C        @ card engine: decrypts the secure area if the ROM has an encrypted one (keeps all registers but r2)
    mov   lr, pc
    bx    r2
6:
    mov   r1, #2                 @ BOOT7_COPIED
    str   r1, [r0, #MB_STATE]
5:  ldr   r1, [r0, #MB_STATE]    @ wait for BOOT9_GO
    cmp   r1, #3
    bne   5b

    mov   r1, #0
    add   r3, r12, #0x180
    strh  r1, [r3]               @ IPCSYNC = 0
    ldr   r1, [r0, #MB_ENTRY]
    ldr   r4, [r0, #MB_MBK]      @ card game: the ARM9 waits for this, then it clears this VRAM bank
    cmp   r4, #2
    moveq r4, #5                 @ BOOT7_LEFT
    streq r4, [r0, #MB_STATE]
    mov   r0, #0
    mov   r2, #0
    mov   r3, #0
    mov   r4, #0
    bx    r1
    .ltorg
boot7_stub_end:
