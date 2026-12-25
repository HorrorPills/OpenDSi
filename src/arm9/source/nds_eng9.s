@ OpenDSi: DS card games: the page call, ARM9 side. Clean-room code. The engine itself (cardeng/eng9.c) is at 02F90000h, above the 4 MB of a DS game.
@ Position independent. nds_patch.c puts it into the body of the game's own (then unused) card DMA function.
@ r0 = ROM address of a page (a multiple of 512), r1 = destination (word aligned; any memory the CPU can write). Changes r0-r3 only.
    .syntax unified
    .arm
    .text
    .global nds_eng9, nds_eng9_end, nds_raw9, nds_raw9_end
nds_eng9:
    cmp   r0, #0x8000            @ a card answers a read below 8000h with 8000h + (address & 1FFh)
    movlo r0, #0x8000
    push  {r12, lr}
    ldr   r2, =0x0200002F        @ MPU region 1 (main RAM): 16 MB in place of 4 MB
    mcr   p15, 0, r2, c6, c1, 0
    ldr   r2, =0x02F90000
    blx   r2
    pop   {r12, pc}
    .ltorg
nds_eng9_end:
@ In place of the SDK's direct reader: r0 = ROM address, r1 = destination, r2 = length.
nds_raw9:
    push  {r12, lr}
    ldr   r3, =0x0200002F
    mcr   p15, 0, r3, c6, c1, 0
    ldr   r3, =0x02F90004
    blx   r3
    pop   {r12, pc}
    .ltorg
nds_raw9_end:
