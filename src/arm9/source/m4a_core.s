@ OpenDSi: the sound mixer loop of gba_m4a.c for the ARM9, the common case:
@ both samples of every step in the current ROM page. Same registers, memory
@ and counts as the C code (DEV M4AVERIFY compares them every call).
@
@ u32 m4a_core(struct m4a_s *s)   (layout: gba_m4a.c)
@ Starts at the per-sample head L. Returns 0: budget used up or near the page
@ end (the state is at L), 1: sample end (the loop's ble), 2: loop finished.
@
@ In registers: r0 r1 = GBA r0 r1, r2 = GBA r3 (sample address), r3 = GBA r9
@ (position), r4 r5 = GBA r6 r7 (output words), r6 = GBA r5 (output pointer,
@ sample counter in bits 30-31), r7 r8 = GBA sl fp (volumes), r9 = host
@ address of ROM address 0 for this page, r10 = counts (instructions | cycles
@ << 16), r11 = end of the page, r12 lr = scratch. The rest in the frame.
    .syntax unified
    .section .text.m4a_core, "ax", %progbits
    .arm

    .equ F_COUNT, 12*4          @ GBA r2
    .equ F_STEP,  13*4          @ GBA r4
    .equ F_OUTER, 14*4          @ GBA r8
    .equ F_IP,    15*4          @ GBA ip
    .equ F_LR,    16*4          @ GBA lr
    .equ F_LIM,   17*4          @ stop when counts reach this
    .equ F_IWRAM, 18*4
    .equ F_PA,    19*4          @ counts: mul .. beq (without MUL m)
    .equ F_PONE,  20*4          @ bic .. sub with one sample read
    .equ F_PTWO,  21*4          @ .. with two
    .equ F_PBEQ,  22*4          @ beq taken
    .equ F_PBACK, 23*4          @ adds, bcc taken
    .equ F_POUT,  24*4          @ adds, bcc, str, str, subs, bgt, ldr, ldr
    .equ F_PEND,  25*4          @ bic, subs, ble taken
    .equ F_PDONE, 26*4          @ adds, bcc, str, str, subs, bgt not taken
    .equ F_ITERS, 27*4          @ output words stored
    .equ FRAME,   28*4

    .global m4a_core
    .type   m4a_core, %function
m4a_core:
    push    {r0, r4-r11, lr}
    sub     sp, sp, #FRAME
    mov     r12, r0
    mov     lr, sp
    ldmia   r12!, {r0-r7}       @ copy the state to the frame (DTCM)
    stmia   lr!, {r0-r7}
    ldmia   r12!, {r0-r7}
    stmia   lr!, {r0-r7}
    ldmia   r12!, {r0-r7}
    stmia   lr!, {r0-r7}
    ldmia   r12, {r0-r3}
    stmia   lr, {r0-r3}
    ldmia   sp, {r0-r11}
    ldr     r12, [sp, #F_LIM]
    cmp     r10, r12
    bhs     out_page

sample:                         @ at L
    mul     r12, r3, r1         @ mul lr, r9, r1
    add     lr, r0, r12, asr #23    @ add lr, r0, lr, asr #23 (the sample)
    mul     r12, r7, lr         @ right: ip = sl * sample, bic, add r6
    bic     r12, r12, #0x00FF0000
    add     r4, r12, r4, ror #8
    mul     r12, r8, lr         @ left
    bic     r12, r12, #0x00FF0000
    str     r12, [sp, #F_IP]
    add     r5, r12, r5, ror #8
    eor     r12, r1, r1, asr #31    @ MUL cycles m = 4 - clz(x|0xFF) / 8
    orr     r12, r12, #0xFF
    clz     r12, r12
    and     r12, r12, #0x18
    sub     r10, r10, r12, lsl #13
    eor     r12, lr, lr, asr #31    @ twice (two MULs by the sample)
    orr     r12, r12, #0xFF
    clz     r12, r12
    and     r12, r12, #0x18
    sub     r10, r10, r12, lsl #14
    ldr     r12, [sp, #F_PA]    @ includes 4 cycles per MUL
    ldr     lr, [sp, #F_STEP]
    add     r10, r10, r12
    add     r3, r3, lr          @ add r9, r9, r4
    movs    r12, r3, lsr #23    @ lsrs lr, r9, #23
    beq     no_step
    ldr     lr, [sp, #F_COUNT]
    bic     r3, r3, #0x3F800000
    cmp     lr, r12             @ subs r2, r2, lr ; ble
    ble     out_end
    sub     lr, lr, r12
    str     lr, [sp, #F_COUNT]
    subs    r12, r12, #1        @ subs lr, lr, #1
    str     r12, [sp, #F_LR]
    ldreq   lr, [sp, #F_PONE]
    ldrne   lr, [sp, #F_PTWO]
    add     r10, r10, lr
    addeq   r0, r0, r1          @ addeq r0, r0, r1
    beq     1f
    add     r2, r2, r12         @ ldrsbne r0, [r3, lr]!
    ldrsb   r0, [r9, r2]
1:  add     r2, r2, #1          @ ldrsb r1, [r3, #1]!
    ldrsb   r1, [r9, r2]
    sub     r1, r1, r0
next:                           @ N: adds r5, r5, #0x40000000 ; bcc L
    adds    r6, r6, #0x40000000
    bcs     word_done
    ldr     r12, [sp, #F_PBACK]
    ldr     lr, [sp, #F_LIM]
    add     r10, r10, r12
    cmp     r10, lr
    blo     sample
    b       out_budget

no_step:
    str     r12, [sp, #F_LR]    @ lr = 0
    ldr     r12, [sp, #F_PBEQ]
    add     r10, r10, r12
    b       next

word_done:                      @ 4 samples: str r7 ; str r6, [r5], #4
    ldr     lr, [sp, #F_IWRAM]
    mov     r12, r6, lsl #17
    add     r12, lr, r12, lsr #17
    str     r5, [r12, #0x630]
    str     r4, [r12]
    add     r6, r6, #4
    ldr     r12, [sp, #F_ITERS]
    add     r12, r12, #1
    str     r12, [sp, #F_ITERS]
    ldr     r12, [sp, #F_OUTER]
    subs    r12, r12, #4        @ subs r8, r8, #4 ; bgt
    str     r12, [sp, #F_OUTER]
    ble     out_done
    ldr     r12, [sp, #F_POUT]
    add     r10, r10, r12
    mov     r12, r6, lsl #17
    add     r12, lr, r12, lsr #17
    ldr     r4, [r12]           @ ldr r6, [r5]
    ldr     r5, [r12, #0x630]   @ ldr r7, [r5, #0x630]
    ldr     r12, [sp, #F_LIM]
    cmp     r10, r12
    bhs     out_budget
    add     r12, r2, #4096      @ the next 4 samples stay in the page
    cmp     r12, r11
    blo     sample
out_page:
out_budget:
    mov     r12, #0
    b       leave
out_end:                        @ ble taken: r12 = step, lr = count
    sub     lr, lr, r12
    str     lr, [sp, #F_COUNT]
    str     r12, [sp, #F_LR]
    ldr     r12, [sp, #F_PEND]
    add     r10, r10, r12
    mov     r12, #1
    b       leave
out_done:
    ldr     r12, [sp, #F_PDONE]
    add     r10, r10, r12
    mov     r12, #2
leave:
    stmia   sp, {r0-r11}
    ldr     lr, [sp, #FRAME]    @ s
    str     r12, [sp, #FRAME]   @ the result, over the saved r0
    mov     r12, sp
    ldmia   r12!, {r0-r7}
    stmia   lr!, {r0-r7}
    ldmia   r12!, {r0-r7}
    stmia   lr!, {r0-r7}
    ldmia   r12!, {r0-r7}
    stmia   lr!, {r0-r7}
    ldmia   r12, {r0-r3}
    stmia   lr, {r0-r3}
    add     sp, sp, #FRAME
    pop     {r0, r4-r11, pc}
    .size   m4a_core, . - m4a_core
