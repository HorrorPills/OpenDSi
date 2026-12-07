@ OpenDSi translator: loads and stores that are not RAM or Game Pak ROM.
@ A memory stub jumps here (ldr pc, [r12, #xl_io]) with:
@   r11 = GBA address, r12 = g, lr = the miss word after the block's `bl`
@   stack: [sp] = saved CPSR (flags), [sp, #4] = saved r0
@ Hit: r11 = host address for the block's load/store, return to lr + 4, the
@ data cost added to r10. Miss: return to lr (the block leaves; the
@ interpreter runs the instruction). Regions 4-7, 14 and 15 go to C.
    .syntax unified
    .section .nwram.text.odsi_xl_io, "ax", %progbits   @ DSi NWRAM (nwcode.c)
    .arm
    .global odsi_xl_io
    .type   odsi_xl_io, %function
odsi_xl_io:
    mov     r0, #0x04000000     @ v117: VCOUNT load: gba_xl_vc first (5 registers saved)
    orr     r0, r0, #6
    cmp     r11, r0
    bne     0f
    push    {r1-r3, r12, lr}
    mov     r0, r12             @ g
    mov     r1, lr              @ the miss word
    mov     r2, r10             @ counts
    bl      gba_xl_vc           @ r0 = host address or 0, r1 = data cost
    cmp     r0, #0
    movne   r11, r0
    addne   r10, r10, r1, lsl #16
    pop     {r1-r3, r12, lr}    @ (flags kept)
    beq     0f                  @ not served: the full helper
    pop     {r0}                @ saved CPSR
    msr     cpsr_f, r0
    pop     {r0}
    add     pc, lr, #4
0:  mov     r0, r11, lsr #24
    sub     r0, r0, #4
    cmp     r0, #4              @ 4..7 -> lower
    subhs   r0, r0, #10         @ 14, 15 -> 0, 1
    cmphs   r0, #2
    bhs     2f
    push    {r1-r12, lr}        @ 13 words: sp 8-byte aligned here
    mov     r0, r12             @ g
    mov     r1, r11             @ address
    mov     r2, sp              @ saved r1-r12, lr, CPSR, r0 (see gba_xl_io)
    mov     r3, lr              @ the miss word; the access instruction follows
    bl      gba_xl_io           @ r0 = host address or 0, r1 = data cost
    movs    r11, r0             @ Z = miss (flags are restored below)
    addne   r10, r10, r1, lsl #16
    pop     {r1-r9}
    add     sp, sp, #8          @ keep r10 (counts) and r11 (result)
    pop     {r12, lr}
    pop     {r0}                @ saved CPSR
    beq     1f
    msr     cpsr_f, r0
    pop     {r0}
    add     pc, lr, #4          @ done: skip the miss word
1:  msr     cpsr_f, r0
    pop     {r0}
    mov     pc, lr              @ miss
2:  pop     {r0}                @ other region: miss
    msr     cpsr_f, r0
    pop     {r0}
    mov     pc, lr
    .size   odsi_xl_io, . - odsi_xl_io
