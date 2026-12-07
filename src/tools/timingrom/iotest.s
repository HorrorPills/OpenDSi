@ OpenDSi translator test ROM (clean-room): loads and stores outside RAM/ROM
@ (the translator's odsi_xl_io path): IE/IF/IME in every width (also enabling
@ an already pending IRQ), TM2/TM3 reload, palette, VRAM, OAM, Flash program
@ and read. ARM code in IWRAM with many registers (some unmapped), Thumb code
@ in ROM with and without prefetch. A timer IRQ about every 700 cycles hashes
@ the interrupted address, flags and registers. Results: hash at 0x03000800,
@ IRQ count 0x03000804, marker 0x600DF00D at 0x030000FC.
@ Build: ./build_iotest.sh   Mac reference: gbaprobe STATE_HASH.
    .syntax unified
    .section .text
    .global _start
    .arm
_start:
    b       reset
    .space  0xC0 - 4

reset:
    msr     cpsr_c, #0xD2           @ IRQ mode
    ldr     sp, =0x03007FA0
    msr     cpsr_c, #0x1F           @ system mode, IRQs on
    ldr     sp, =0x03007E00
    ldr     r0, =irq_handler
    ldr     r1, =0x03007FFC
    str     r0, [r1]
    ldr     r0, =0x03000800         @ hash and IRQ count
    mov     r1, #0
    str     r1, [r0]
    str     r1, [r0, #4]
    mov     r0, #0x04000000
    mov     r1, #0x08               @ VBlank IRQ
    strh    r1, [r0, #4]
    add     r0, r0, #0x100
    ldr     r1, =0x00C0FD44         @ TM0: reload 65536-700, IRQ, start
    str     r1, [r0]
    mov     r0, #0x04000000
    add     r0, r0, #0x200
    mov     r1, #0x09               @ IE: VBlank + TM0
    strh    r1, [r0]
    mov     r1, #1
    strh    r1, [r0, #8]            @ IME
    ldr     r0, =0x04000108         @ TM2 free-running, no IRQ: overflows between syncs
    ldr     r1, =0x0080FF00
    str     r1, [r0]

    @ copy the ARM test to IWRAM
    ldr     r0, =arm_test_start
    ldr     r1, =arm_test_end
    ldr     r2, =0x03002000
1:  ldr     r3, [r0], #4
    str     r3, [r2], #4
    cmp     r0, r1
    blo     1b

    mov     r11, #0                 @ pass
pass:
    mov     r0, #0x04000000
    add     r0, r0, #0x200
    tst     r11, #1
    ldreq   r1, =0x4317             @ prefetch on
    ldrne   r1, =0x0317             @ prefetch off
    strh    r1, [r0, #4]            @ WAITCNT
    ldr     r0, =thumb_test + 1
    mov     lr, pc
    bx      r0
    ldr     r0, =0x03002000
    mov     lr, pc
    bx      r0
    ldr     r0, =arm_test_start     @ the same ARM code from ROM
    mov     lr, pc
    bx      r0
    add     r11, r11, #1
    cmp     r11, #4
    blo     pass

    mov     r0, #0x04000000         @ done: IME off, marker
    add     r0, r0, #0x200
    mov     r1, #0
    strh    r1, [r0, #8]
    ldr     r0, =0x030000FC
    ldr     r1, =0x600DF00D
    str     r1, [r0]
2:  b       2b

irq_handler:
    mov     r0, #0x04000000
    add     r0, r0, #0x200
    ldrh    r1, [r0, #2]            @ IF
    strh    r1, [r0, #2]            @ acknowledge
    ldr     r2, [sp, #20]           @ interrupted address + 4 (BIOS stub frame)
    mrs     r3, spsr
    ldr     r0, =0x03000800
    ldr     r12, [r0]
    add     r12, r2, r12, ror #7
    eor     r12, r12, r3, ror #3
    add     r12, r12, r1
    add     r12, r12, r4            @ interrupted r4-r7 (the stub keeps them)
    eor     r12, r12, r5, ror #11
    add     r12, r12, r6, ror #17
    eor     r12, r12, r7, ror #23
    str     r12, [r0]
    ldr     r2, [r0, #4]
    add     r2, r2, #1
    str     r2, [r0, #4]
    bx      lr
    .ltorg

@ ---------------- ARM: many registers, all widths, IWRAM and ROM --------
    .align  2
arm_test_start:
    push    {r4-r11, lr}
    mov     r0, #0x04000000
    add     r0, r0, #0x200          @ r0: IE
    mov     r1, #0x05000000         @ palette
    mov     r2, #0x06000000         @ VRAM
    mov     r3, #0x07000000         @ OAM
    mov     r4, #0x0E000000         @ Flash
    mov     r5, #0x12
    mov     r6, #0                  @ hash
    mov     r12, #150
    ldr     r14, =0x5555
    add     r14, r14, r4            @ 0x0E005555
3:  ldrh    r7, [r0]                @ IE
    ldrh    r8, [r0, #2]            @ IF
    ldr     r9, [r0]                @ IE | IF
    ldrh    r10, [r0, #8]           @ IME
    ldrb    r11, [r0, #9]
    add     r6, r7, r6, ror #5
    eor     r6, r6, r8
    add     r6, r6, r9
    add     r6, r6, r10, ror #3
    add     r6, r6, r11
    ldrsb   r11, [r0]
    ldrsh   r10, [r0, #2]
    add     r6, r6, r11
    eor     r6, r6, r10
    mov     r7, #0
    strh    r7, [r0, #8]            @ IME off
    mov     r7, #0x09
    strh    r7, [r0]                @ IE
    mov     r8, #1
    strh    r8, [r0, #8]            @ IME on (a pending IRQ is taken here)
    add     r6, r6, r12
    mov     r7, #0
    strb    r7, [r0, #8]            @ IME byte
    mov     r7, #1
    str     r7, [r0, #8]            @ IME word
    mov     r9, #0x40               @ IE without the timer
    orr     r9, r9, #0x09
    strb    r9, [r0]
    tst     r12, #7
    movne   r9, #0
    strhne  r9, [r0, #2]            @ IF: ack nothing
    ldrheq  r9, [r0, #2]
    strheq  r9, [r0, #2]            @ IF: ack all (sometimes)
    add     r6, r6, r9
    sub     r7, r0, #0x100          @ 0x04000100
    ldrh    r9, [r7, #8]            @ TM2 count
    add     r6, r6, r9
    orr     r9, r6, #0xFF00         @ TM2 reload while running (short periods)
    strh    r9, [r7, #8]
    strh    r12, [r7, #12]          @ TM3 reload while stopped
    mov     r9, #0x80
    strh    r9, [r7, #14]           @ start TM3
    ldrh    r9, [r7, #12]
    eor     r6, r6, r9, ror #3
    mov     r9, #0
    strh    r9, [r7, #14]           @ stop TM3
    ldrh    r9, [r7, #12]           @ TM3 count after the stop
    eor     r6, r6, r9, ror #7
    mov     r9, #0x80
    strh    r9, [r7, #14]           @ start TM3 again (counter = reload)
    add     r6, r6, r12             @ some cycles between start and stop
    eor     r6, r6, r6, ror #9
    tst     r12, #3
    addeq   r6, r6, #5
    mov     r9, #0
    strh    r9, [r7, #14]           @ stop TM3
    ldrh    r9, [r7, #12]           @ count: cycles between start and stop
    add     r6, r6, r9
    ldr     r9, =0xFF00             @ TM3 with IRQ, overflow 256 cycles after the start
    strh    r9, [r7, #12]           @ (an event before the planned one: interpreter)
    mov     r9, #0xC0
    strh    r9, [r7, #14]
    add     r6, r6, r6, ror #3
    mov     r9, #0
    strh    r9, [r7, #14]           @ stop
    ldrh    r9, [r7, #12]
    add     r6, r6, r9
    mov     r9, #0                  @ TM3 with IRQ, prescaler 1024, overflow far away (native)
    strh    r9, [r7, #12]
    mov     r9, #0xC3
    strh    r9, [r7, #14]
    eor     r6, r6, r12, ror #5
    mov     r9, #0
    strh    r9, [r7, #14]           @ stop
    ldrh    r9, [r7, #12]
    add     r6, r6, r9
    ldrh    r9, [r0, #2]            @ IF: TM3 flag (bit 6)
    and     r9, r9, #0x40
    add     r6, r6, r9
    @ palette / VRAM / OAM
    add     r7, r12, r12            @ offset
    strh    r6, [r1, r7]
    strb    r12, [r1, r12]
    ldrh    r8, [r1, r7]
    ldrsb   r9, [r1, r12]
    add     r6, r6, r8
    eor     r6, r6, r9
    str     r6, [r2, r12, lsl #2]
    ldr     r8, [r2, r12, lsl #2]
    strh    r8, [r2, r7]
    strb    r8, [r2, r5]
    ldrsh   r9, [r2, r7]
    ldrb    r10, [r2, r5]
    add     r6, r6, r8, ror #9
    add     r6, r6, r9
    eor     r6, r6, r10
    strh    r6, [r3, r7]
    strb    r6, [r3, r12]
    str     r6, [r3, r12, lsl #2]
    ldrh    r8, [r3, r7]
    ldr     r9, [r3, r12, lsl #2]
    add     r6, r6, r8
    eor     r6, r6, r9
    @ Flash: program byte r12 at 0x0E000100 + r12 + pass * 256, read back
    mov     r8, #0xAA
    strb    r8, [r14]
    mov     r8, #0x55
    sub     r9, r14, #0x2A00
    sub     r9, r9, #0xAB           @ 0x0E002AAA
    strb    r8, [r9]
    mov     r8, #0xA0
    strb    r8, [r14]
    add     r9, r4, #0x100
    add     r9, r9, r12
    add     r9, r9, r11, lsl #8
    strb    r6, [r9]
    ldrb    r10, [r9]
    ldrsb   r8, [r9]
    add     r6, r6, r10
    eor     r6, r6, r8, ror #13
    ldr     r10, =0x03000800
    ldr     r8, [r10]
    add     r6, r6, r8
    subs    r12, r12, #1
    bne     3b
    ldr     r10, =0x03000808
    str     r6, [r10]
    pop     {r4-r11, lr}
    bx      lr
    .ltorg
    .align  2
arm_test_end:

@ ---------------- Thumb in ROM: I/O and video memory --------------------
    .thumb
    .thumb_func
thumb_test:
    push    {r4-r7, lr}
    ldr     r4, =0x04000200
    ldr     r5, =0x06010000
    movs    r6, #0
    movs    r7, #200
4:  ldrh    r0, [r4]
    ldrh    r1, [r4, #2]
    ldr     r2, [r4]
    ldrh    r3, [r4, #8]
    adds    r6, r0
    eors    r6, r1
    adds    r6, r2
    adds    r6, r3
    movs    r0, #0
    strh    r0, [r4, #8]            @ IME off
    movs    r0, #0x09
    strh    r0, [r4]
    movs    r0, #1
    strh    r0, [r4, #8]            @ IME on
    adds    r6, #3
    strh    r1, [r4, #2]            @ ack what was set
    lsls    r0, r7, #2
    str     r6, [r5, r0]
    ldr     r1, [r5, r0]
    strh    r1, [r5, r7]
    movs    r2, #2
    ldrsh   r3, [r5, r2]
    ldrsb   r2, [r5, r2]
    adds    r6, r1
    eors    r6, r3
    adds    r6, r2
    strb    r6, [r5, r7]
    ldrb    r1, [r5, r7]
    adds    r6, r1
    subs    r7, #1
    bne     4b
    ldr     r0, =0x0300080C
    str     r6, [r0]
    pop     {r4-r7}
    pop     {r0}
    bx      r0
    .ltorg
    .ascii  "FLASH1M_V103\0"
    .align  2
