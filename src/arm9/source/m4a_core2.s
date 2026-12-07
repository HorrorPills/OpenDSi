@ OpenDSi: fast path of the sound mixer loop (gba_m4a.c), ARM9 assembly.
@ Used only when the sample values keep every MUL at m = 1: r0 and r0 + r1
@ are sign-extended bytes, the position r9 < 2^23 and the step r4 <
@ 0x3F800000 (checked by the caller). Then r1 stays in -255..255 and the
@ interpolated sample in -128..127 (both come from ldrsb), so each pass has
@ a constant cycle count per path and the loop needs no MUL-cycle code.
@ Same registers, memory and counts as the C code (DEV M4AVERIFY).
@
@ u32 m4a_core2(struct m4a2 *s)   (layout: gba_m4a.c, m4a2_t)
@ Starts at the per-sample head L. Returns 0: budget used up or near the page
@ end (the state is at L), 1: sample end (the loop's ble), 2: loop finished.
@
@ Registers: r0 r1 = GBA r0 r1, r2 = GBA r3 (sample address), r3 = GBA r9,
@ r4 r5 = GBA r6 r7, r6 = GBA r5, r7 r8 = GBA sl fp, r9 = host address of
@ ROM address 0 for this page, r10 = budget left (limit - counts; counts =
@ instructions | cycles << 16), r11 = GBA r4 (step), r12 lr = scratch.
    .syntax unified
#ifdef ODSI_DEV
    .section .text.m4a_core2, "ax", %progbits
#else
    .section .itcm.text.m4a_core2, "ax", %progbits   @ release: ITCM (as gba_m4a_fast, GBA_M4AFAST)
#endif
    .arm

    .equ F_COUNT, 12*4          @ GBA r2
    .equ F_OUTER, 13*4          @ GBA r8
    .equ F_IP,    14*4          @ GBA ip
    .equ F_LR,    15*4          @ GBA lr
    .equ F_IWRAM, 16*4
    .equ F_KNS,   17*4          @ pass without a sample step (L .. bcc taken)
    .equ F_K1,    18*4          @ pass with one sample read
    .equ F_K2,    19*4          @ pass with two sample reads
    .equ F_KEND,  20*4          @ mul .. ble taken (sample end)
    .equ F_WCONT, 21*4          @ word stored, loop goes on: added to the pass
    .equ F_WDONE, 22*4          @ word stored, loop ends
    .equ F_ITERS, 23*4          @ output words stored
    .equ F_PGEND, 24*4          @ end of the ROM page (GBA address)
    .equ FRAME,   25*4

    .global m4a_core2
    .type   m4a_core2, %function
m4a_core2:
    push    {r0, r4-r11, lr}
    sub     sp, sp, #FRAME
    mov     r12, r0
    mov     lr, sp
    ldmia   r12!, {r0-r7}       @ copy the state to the frame (DTCM stack)
    stmia   lr!, {r0-r7}
    ldmia   r12!, {r0-r7}
    stmia   lr!, {r0-r7}
    ldmia   r12!, {r0-r7}
    stmia   lr!, {r0-r7}
    ldr     r0, [r12]
    str     r0, [lr]
    ldmia   sp, {r0-r11}
    cmp     r10, #0
    ble     out_none

sample:                         @ at L
    mul     r12, r3, r1         @ mul lr, r9, r1
    add     r3, r3, r11         @ add r9, r9, r4 (r9 is not read again before)
    add     lr, r0, r12, asr #23    @ add lr, r0, lr, asr #23 (the sample)
    mul     r12, r7, lr         @ right: ip = sl * sample, bic, add r6
    bic     r12, r12, #0x00FF0000
    add     r4, r12, r4, ror #8
    mul     r12, r8, lr         @ left
    movs    lr, r3, lsr #23     @ lsrs lr, r9, #23 ; beq N
    bic     r12, r12, #0x00FF0000
    add     r5, r12, r5, ror #8
    bne     step
    ldr     lr, [sp, #F_KNS]    @ no step: GBA lr = 0, ip = r12
    adds    r6, r6, #0x40000000 @ N: adds r5, r5, #0x40000000 ; bcc L
    bcs     word_ns
    subs    r10, r10, lr
    bgt     sample
    b       out_l0

step:
    bic     r3, r3, #0x3F800000
    str     r12, [sp, #F_IP]
    ldr     r12, [sp, #F_COUNT]
    subs    r12, r12, lr        @ subs r2, r2, lr ; ble END
    str     r12, [sp, #F_COUNT]
    ble     out_end
    subs    lr, lr, #1          @ subs lr, lr, #1
    addeq   r0, r0, r1          @ addeq r0, r0, r1
    addne   r2, r2, lr          @ ldrsbne r0, [r3, lr]!
    ldrsbne r0, [r9, r2]
    ldreq   r12, [sp, #F_K1]
    ldrne   r12, [sp, #F_K2]
    add     r2, r2, #1          @ ldrsb r1, [r3, #1]!
    ldrsb   r1, [r9, r2]
    adds    r6, r6, #0x40000000
    bcs     word_s
    sub     r1, r1, r0          @ sub r1, r1, r0
    subs    r10, r10, r12
    bgt     sample
    b       out_l1

word_ns:                        @ 4 samples: str r7 ; str r6, [r5], #4
    sub     r10, r10, lr        @ the pass
    str     r12, [sp, #F_IP]
    mov     lr, #0
    b       word

word_s:
    sub     r1, r1, r0
    sub     r10, r10, r12
word:
    str     lr, [sp, #F_LR]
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
    subs    r12, r12, #4        @ subs r8, r8, #4 ; bgt O
    str     r12, [sp, #F_OUTER]
    ble     out_done
    ldr     r12, [sp, #F_WCONT]
    sub     r10, r10, r12
    mov     r12, r6, lsl #17    @ O: ldr r6, [r5] ; ldr r7, [r5, #0x630]
    add     r12, lr, r12, lsr #17
    ldr     r4, [r12]
    ldr     r5, [r12, #0x630]
    ldr     lr, [sp, #F_PGEND]
    add     r12, r2, #1024      @ the next 4 samples stay in the page (4 x < 128 bytes + 1; was 4096)
    cmp     r12, lr
    bhs     out_lf
    cmp     r10, #0
    bgt     sample
out_lf:                         @ at L after the outer loads: lr, ip already in the frame
    mov     r12, #0
    b       leave_noregs

out_none:                       @ no pass fits: nothing changed
    mov     r12, #0
    b       leave_noregs
out_l0:                         @ at L after a pass without a step
    str     r12, [sp, #F_IP]
    mov     lr, #0
    str     lr, [sp, #F_LR]
    mov     r12, #0
    b       leave_noregs
out_l1:                         @ at L after a step: lr = step - 1, ip in the frame
    str     lr, [sp, #F_LR]
    mov     r12, #0
    b       leave_noregs
out_end:                        @ ble taken: lr = step, count already stored
    str     lr, [sp, #F_LR]
    ldr     r12, [sp, #F_KEND]
    sub     r10, r10, r12
    mov     r12, #1
    b       leave_noregs
out_done:
    ldr     r12, [sp, #F_WDONE]
    sub     r10, r10, r12
    mov     r12, #2
leave_noregs:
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
    ldr     r0, [r12]
    str     r0, [lr]
    add     sp, sp, #FRAME
    pop     {r0, r4-r11, pc}
    .size   m4a_core2, . - m4a_core2
