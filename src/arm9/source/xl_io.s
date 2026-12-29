@ OpenDSi translator: loads and stores that are not RAM or Game Pak ROM.
@ A memory stub jumps here (ldr pc, [r12, #xl_io]) with:
@   r11 = GBA address, r12 = g, lr = the miss word after the block's `bl`
@   stack: [sp] = saved CPSR (flags), [sp, #4] = saved r0
@ Hit: r11 = host address for the block's load/store, return to lr + 4, the
@ data cost added to r10. Miss: return to lr (the block leaves; the
@ interpreter runs the instruction). Regions 0, 1 (v123), 4-7, 10-15 (v151b: 10-13) go to C.
    .syntax unified
    .section .itcm.text.xlio, "ax", %progbits   @ v151n: ITCM (was NWRAM: a9lib 0.4 % est)
    .arm
    .global odsi_xl_io
    .type   odsi_xl_io, %function
odsi_xl_io:
    mov     r0, r11, lsr #24
    cmp     r0, #2              @ v123: 0x00 BIOS / 0x01 unmapped -> C (v105 loads;
    blo     3f                  @ the filter below sent them to the miss)
    sub     r0, r0, #4
    cmp     r0, #4              @ 4..7 -> lower
    subhs   r0, r0, #6          @ v151b: 10..15 -> 0..5 (Game Pak WS1/WS2 loads, save)
    cmphs   r0, #0xF6           @ T148: 0x10-0xFF -> 6..0xF5 too (was #6: every store there left native code; DKC 1: 1,680 per frame)
    bhs     2f                  @ 8, 9: negative
3:  push    {r1-r12, lr}        @ 13 words: sp 8-byte aligned here
    mov     r0, r12             @ g
    add     r1, r12, #0x1600    @ v152e (review E3): g->hbl_lazy (0x16BB) set: gba_xl_io_hbl
    ldrb    r1, [r1, #0xBB]     @ (checks for a lazy VBlank-line HBlank DMA in the pending cycles)
    cmp     r1, #0
    ldreq   ip, =gba_xl_io      @ (ip = r12: g is in r0 and on the stack)
    ldrne   ip, =gba_xl_io_hbl
    mov     r1, r11             @ address
    mov     r2, sp              @ saved r1-r12, lr, CPSR, r0 (see gba_xl_io)
    mov     r3, lr              @ the miss word; the access instruction follows
    blx     ip                  @ r0 = host address or 0, r1 = data cost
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
    .ltorg
    .size   odsi_xl_io, . - odsi_xl_io

@ The generic scalar I/O entry can use this leaf for ordinary DMA
@ registers. See xl_io_do and io_read_cpu. Never touch CNT_H on a write.
@ The caller has already flushed the instruction count into r10.
    .section .nwtail, "ax", %progbits
    .balign 32
    .global odsi_xl_dma
    .type odsi_xl_dma, %function
odsi_xl_dma:
    sub     r0, r11, #0x04000000
    sub     r0, r0, #0xb0
    cmp     r0, #48
    ldrhs   pc, =xl_vbyte        @ T84: VRAM byte stores first (gba_video.c), others to odsi_xl_io there
    tst     r0, #1
    ldrne   pc, =odsi_xl_io
    push    {r1-r5}
    add     r1, r12, #0x1600
    ldrb    r2, [r1, #0xbb]      @ T82: hbl_lazy only (irq_lazy: DMA registers and dma_run never see IF/IE/timers)
    ldrb    r3, [r12, #0x87]     @ pf_live
    orrs    r2, r2, r3
    bne     .Lother
    ldr     r2, [r1, #0xa4]      @ tick_pending
    ldr     r3, [r1, #0xb0]      @ ins_pending
    add     r2, r2, r3
    ldr     r3, [r12, #0xb4]     @ xl_used
    add     r2, r2, r3
    mov     r3, r10, lsl #16
    add     r2, r2, r3, lsr #16
    ldr     r3, [r1, #0xa8]      @ next_event
    add     r2, r2, r10, asr #16    @ T139: signed
    cmp     r2, r3
    bhs     .Lother

    add     r4, r12, #0xa00
    add     r4, r4, #0x54        @ io + 0xb0
    add     r4, r4, r0
    cmp     r0, #24
    subhs   r0, r0, #24
    cmp     r0, #12
    subhs   r0, r0, #12          @ offset in this channel, 0..10
    ldr     r1, [lr, #4]
    bic     r2, r1, #0xf000
    tst     r1, #0x100000        @ load
    bne     .Lread
    and     r3, r1, #0xf000
    cmp     r3, #0x9000          @ only mapped store registers
    bhi     .Lother
    ldr     r3, =0xe58b0000
    cmp     r2, r3
    bne     .Lhalfstore
    tst     r0, #3
    bne     .Lother
    cmp     r0, #8               @ would also write CNT_H
    bhs     xl_dmago             @ T79: CNT_L + CNT_H (gba_mem.c; declines go to odsi_xl_io)
    mov     r5, #2
    ldrb    r3, [r12, #0x68]     @ tn32[4]
    b       .Lstore
.Lhalfstore:
    ldr     r3, =0xe1cb00b0
    cmp     r2, r3
    bne     .Lother
    cmp     r0, #10
    beq     xl_dmago             @ T79: CNT_H
    mov     r5, #1
    ldrb    r3, [r12, #0x48]     @ tn16[4]
.Lstore:
    ldr     r1, [r12, #0xf4]
    ldr     r2, [r12, #0xf8]
    add     r1, r1, r5           @ epoch once per halfword
    add     r2, r2, #2           @ wr16/32 plus gba_write16/32
    str     r1, [r12, #0xf4]
    str     r2, [r12, #0xf8]
    mov     r11, r4              @ caller executes its original STR(H)
    add     r10, r10, r3, lsl #16
.Lpatch:                         @ T124: the next time this site goes to rs_sth / rs_stw / rs_ld
    push    {r12, lr}
    mov     r0, lr
    mov     r1, r11             @ T212: a store: the host address of the register
    mov     lr, pc
    ldr     pc, =gba_pg_patch
    pop     {r12, lr}
    b       .Ldone2

.Lread:
    cmp     r0, #8               @ address reads use open bus
    ldrlo   pc, =xl_unm          @ T222: or the store of a register without a DSi register to an address
    ldr     r3, =0xe59b0000
    cmp     r2, r3
    bne     .Lhalfread
    cmp     r0, #8
    bne     .Lother
    ldrh    r1, [r4, #2]         @ count reads as zero
    mov     r5, #2
    ldrb    r3, [r12, #0x68]
    b       .Lmask
.Lhalfread:
    ldr     r3, =0xe1db00b0
    cmp     r2, r3
    ldrne   pc, =xl_unm          @ T183: a store of a register without a DSi register?
    cmp     r0, #8
    moveq   r1, #0
    ldrhne  r1, [r4]
    mov     r5, #1
    ldrb    r3, [r12, #0x48]
.Lmask:
    and     r0, r11, #0xff
    cmp     r0, #0xdc           @ only channel 3 has Game Pak DRQ
    biclo   r1, r1, #0x800
    bic     r1, r1, #31
    cmp     r5, #2
    moveq   r1, r1, lsl #16
    ldr     r11, =xl_sink
    str     r1, [r11]
    ldr     r1, [r12, #0xfc]
    ldr     r2, [r12, #0x108]
    add     r1, r1, r5           @ io_reads
    orr     r2, r2, #4           @ io_mask
    str     r1, [r12, #0xfc]
    str     r2, [r12, #0x108]
    str     lr, [r12, #0xec]     @ bus_site
    add     r3, r3, #1           @ load internal cycle
.Ldone:
    add     r10, r10, r3, lsl #16
    b       .Lpatch
.Ldone2:
    pop     {r1-r5}
    pop     {r0}
    msr     cpsr_f, r0
    pop     {r0}
    add     pc, lr, #4
.Lother:
    pop     {r1-r5}
    ldr     pc, =odsi_xl_io
    .ltorg
    .size odsi_xl_dma, . - odsi_xl_dma

@ T183: ldr lr, [r12, #reg]; str lr, [r11] at a DMA register: the next time the site goes to rs_stwu (xlate.c); now the old route.
    .section .late9x, "ax", %progbits
    .arm
    .balign 4
xl_unm:
    mov     r3, r1, lsr #12
    ldr     r5, =0xe59ce
    cmp     r3, r5
    bne     1f
    push    {r12, lr}
    mov     r0, lr
    mov     lr, pc
    ldr     pc, =gba_pg_patch
    pop     {r12, lr}
1:  pop     {r1-r5}
    ldr     pc, =odsi_xl_io
    .ltorg
