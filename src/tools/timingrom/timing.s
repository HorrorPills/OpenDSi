@ OpenDSi timing test ROM (clean-room). Each test routine runs 30 times;
@ timer 0 (prescaler 1) measures every call; the sum of the 16-bit deltas
@ is stored at IWRAM 0x03000000 + 4 * test. Calls 1-30: the translator
@ takes the routine over after a few calls, so the sums compare the
@ interpreter (reference) with interpreter + native code.
@ Build: ./build.sh   Run: host gbaprobe / DSi GBAPROBE + IWDUMP.

    .syntax unified
    .section .text
    .global _start
    .arm
_start:
    b       reset
    .space  0xC0 - 4                @ header (filled by build.sh)

reset:
    mov     r0, #0x04000000
    add     r1, r0, #0x200
    ldr     r2, =0x4317             @ WAITCNT: WS0 3,1 + prefetch (Pokemon setting)
    strh    r2, [r1, #4]
    ldr     sp, =0x03007F00
    ldr     r0, =main + 1
    bx      r0

    .ltorg
    .thumb
    .thumb_func
main:
    ldr     r0, =0x04000102
    movs    r1, #0x80
    strh    r1, [r0]                @ timer 0 on, prescaler 1
    @ copy the RAM routines to IWRAM 0x03001000 and EWRAM 0x02010000
    ldr     r0, =ram_code
    ldr     r1, =ram_code_end
    ldr     r2, =0x03001000
    ldr     r3, =0x02010000
1:  ldr     r4, [r0]
    str     r4, [r2]
    str     r4, [r3]
    adds    r0, #4
    adds    r2, #4
    adds    r3, #4
    cmp     r0, r1
    blo     1b
    ldr     r0, =0x03002300         @ plot source: nibble pattern
    ldr     r1, =0x8F0A3C51
    movs    r2, #16
2:  str     r1, [r0]
    adds    r0, #4
    subs    r2, #1
    bne     2b
    movs    r7, #0                  @ test index (pass 1: + 32)
    ldr     r6, =tests
next_test:
    movs    r0, #31
    ands    r0, r7
    lsls    r0, r0, #2
    ldr     r5, [r6, r0]            @ routine address (| 1 for Thumb)
    cmp     r5, #0
    beq     pass_end
    movs    r4, #0                  @ sum
    movs    r3, #30                 @ calls
call_loop:
    push    {r3}
    ldr     r0, =0x04000100
    ldrh    r1, [r0]
    push    {r1}
    bl      call_r5
    ldr     r0, =0x04000100
    ldrh    r2, [r0]
    pop     {r1}
    subs    r2, r2, r1
    lsls    r2, r2, #16
    lsrs    r2, r2, #16
    adds    r4, r4, r2
    pop     {r3}
    subs    r3, #1
    bne     call_loop
    ldr     r0, =0x03000000
    lsls    r1, r7, #2
    str     r4, [r0, r1]
    adds    r7, #1
    b       next_test
pass_end:
    cmp     r7, #32
    bhs     done
    ldr     r0, =0x04000004
    movs    r1, #0x10
    strh    r1, [r0]                @ DISPSTAT: HBlank IRQ enable -> an event every HBlank
    movs    r7, #32
    b       next_test
done:
    ldr     r0, =0x02030000         @ checksum of the plot output -> 0x030000F8
    movs    r1, #0
    movs    r2, #64
3:  ldr     r3, [r0]
    adds    r1, r1, r3
    lsls    r3, r1, #5
    lsrs    r1, r1, #27
    orrs    r1, r3
    adds    r0, #4
    subs    r2, #1
    bne     3b
    ldr     r0, =0x030000F8
    str     r1, [r0]
    ldr     r0, =0x030000FC
    ldr     r1, =0x600DF00D
    str     r1, [r0]                @ end marker
1:  b       1b

    .thumb_func
call_r5:
    bx      r5

    .ltorg
    .align 2
tests:
    .word t_empty + 1, t_ldr_iw + 1, t_ldr_ew + 1, t_ldr_rom + 1, t_str + 1
    .word t_pushpop + 1, t_mul + 1, t_shiftreg + 1, t_literal + 1, t_call + 1
    .word t_ldmstm + 1, t_cond + 1
    .word 0x03001000 + (r_thumb_iw - ram_code) + 1
    .word 0x02010000 + (r_thumb_iw - ram_code) + 1
    .word 0x03001000 + (r_arm - ram_code)
    .word 0x02010000 + (r_arm - ram_code)
    .word t_halfbyte + 1, t_rom_ldm + 1
    .word t_lit_data + 1, t_hireg + 1, t_io + 1, t_long + 1
    .word 0x03001000 + (r_arm2 - ram_code)
    .word t_fwd + 1
    .word 0x03001000 + (r_plotw - ram_code)
    .word t_bnext + 1
    .word 0

@ ---- Thumb tests in ROM (each: 40-iteration loop) ----
    .thumb_func
t_empty:
    movs    r0, #40
1:  subs    r0, #1
    bne     1b
    bx      lr

    .thumb_func
t_ldr_iw:
    ldr     r1, =0x03002000
    movs    r0, #40
1:  ldr     r2, [r1]
    ldr     r2, [r1, #4]
    subs    r0, #1
    bne     1b
    bx      lr

    .thumb_func
t_ldr_ew:
    ldr     r1, =0x02020000
    movs    r0, #40
1:  ldr     r2, [r1]
    ldrh    r2, [r1, #2]
    subs    r0, #1
    bne     1b
    bx      lr

    .thumb_func
t_ldr_rom:
    ldr     r1, =tests
    movs    r0, #40
1:  ldr     r2, [r1]
    adds    r2, #1
    subs    r0, #1
    bne     1b
    bx      lr

    .thumb_func
t_str:
    ldr     r1, =0x03002000
    ldr     r3, =0x02020000
    movs    r0, #40
1:  str     r0, [r1]
    strh    r0, [r3, #2]
    strb    r0, [r1, #5]
    subs    r0, #1
    bne     1b
    bx      lr

    .thumb_func
t_pushpop:
    push    {r4-r7, lr}
    movs    r0, #40
1:  push    {r1-r3}
    pop     {r1-r3}
    subs    r0, #1
    bne     1b
    pop     {r4-r7, pc}

    .thumb_func
t_mul:
    movs    r0, #40
    ldr     r1, =0x00012345
    movs    r2, #3
1:  muls    r2, r1
    movs    r3, #7
    muls    r3, r0
    subs    r0, #1
    bne     1b
    bx      lr

    .thumb_func
t_shiftreg:
    movs    r0, #40
    movs    r1, #3
1:  movs    r2, #200
    lsls    r2, r1
    lsrs    r2, r1
    subs    r0, #1
    bne     1b
    bx      lr

    .thumb_func
t_literal:
    movs    r0, #40
1:  ldr     r1, =0x12345678
    ldr     r2, =0x9ABCDEF0
    subs    r0, #1
    bne     1b
    bx      lr
    .ltorg

    .thumb_func
t_call:
    push    {lr}
    movs    r0, #40
1:  bl      leaf
    subs    r0, #1
    bne     1b
    pop     {pc}
    .thumb_func
leaf:
    adds    r1, #1
    bx      lr

    .thumb_func
t_ldmstm:
    push    {r4, lr}
    ldr     r4, =0x03002100
    movs    r0, #40
1:  adds    r1, r4, #0
    stmia   r1!, {r0, r2, r3}
    adds    r1, r4, #0
    ldmia   r1!, {r2, r3}
    subs    r0, #1
    bne     1b
    pop     {r4, pc}

    .thumb_func
t_cond:
    movs    r0, #40
    movs    r1, #0
1:  lsrs    r2, r0, #1
    bcc     2f
    adds    r1, #3
2:  cmp     r1, #50
    bgt     3f
    adds    r1, #1
3:  subs    r0, #1
    bne     1b
    bx      lr

    .thumb_func
t_halfbyte:
    ldr     r1, =0x03002000
    ldr     r3, =tests
    movs    r0, #40
1:  ldrb    r2, [r1, #1]
    ldrsh   r2, [r1, r0]
    ldrh    r2, [r3, #2]
    subs    r0, #1
    bne     1b
    bx      lr

    .thumb_func
t_rom_ldm:
    ldr     r1, =tests
    movs    r0, #40
1:  ldr     r2, [r1, #4]
    ldr     r2, [r1, #8]
    movs    r3, #1
    subs    r0, #1
    bne     1b
    bx      lr
    .ltorg

    .thumb_func
t_lit_data:
    ldr     r1, =0x03002000
    movs    r0, #40
1:  ldr     r3, =0x11223344
    ldr     r2, [r1]
    ldr     r3, =0x55667788
    adds    r2, r3
    str     r2, [r1, #4]
    subs    r0, #1
    bne     1b
    bx      lr
    .ltorg

    .thumb_func
t_hireg:
    push    {lr}
    movs    r0, #40
1:  mov     r8, r0
    add     r8, r0
    mov     r9, r8
    cmp     r8, r9
    sub     sp, #8
    str     r0, [sp, #4]
    ldr     r2, [sp, #4]
    add     sp, #8
    subs    r0, #1
    bne     1b
    pop     {pc}

    .thumb_func
t_io:
    ldr     r1, =0x04000006
    movs    r0, #40
1:  ldrh    r2, [r1]                @ VCOUNT: I/O (native code exits before it)
    adds    r2, #1
    subs    r0, #1
    bne     1b
    bx      lr

    .thumb_func
t_long:
    ldr     r0, =2500
1:  subs    r0, #1
    bne     1b
    bx      lr
    .ltorg

@ Control flow like a scheduler loop: loop head is a load, forward
@ branches taken / not taken, a label followed by a conditional branch.
    .thumb_func
t_fwd:
    push    {r4-r7, lr}
    ldr     r4, =0x03002200
    movs    r2, #0
    movs    r5, #60
    movs    r6, #0
1:  ldrb    r1, [r4, #0]
    adds    r1, #37
    strb    r1, [r4, #0]
    movs    r0, #199
    tst     r0, r1
    beq     5f
    movs    r0, #64
    tst     r0, r1
    beq     2f
    cmp     r2, #0
    bne     4f
    adds    r2, #1
    ldrb    r6, [r4, #19]
    ldr     r7, [r4, #44]
    b       5f
2:  cmp     r2, #3
    bne     5f
4:  ldrb    r0, [r4, #1]
    cmp     r0, r6
    bcs     6f
    adds    r6, r0, #0
    ldr     r7, [r4, #44]
    b       5f
6:  bhi     5f
    ldr     r0, [r4, #44]
    cmp     r0, r7
5:  subs    r5, #1
    bne     1b
    pop     {r4-r7, pc}

    .thumb_func
t_bnext:                                @ B to the next instruction (still a pipeline refill)
    movs    r0, #40
1:  b       2f
2:  subs    r0, #1
    bne     1b
    bx      lr

@ ---- routines copied to IWRAM and EWRAM ----
    .align 2
ram_code:
    .thumb
    .thumb_func
r_thumb_iw:
    ldr     r1, =0x03002000
    movs    r0, #40
1:  ldr     r2, [r1]
    str     r2, [r1, #8]
    adds    r2, #1
    subs    r0, #1
    bne     1b
    bx      lr
    .ltorg
    .align 2
    .arm
r_arm:
    stmfd   sp!, {r4-r6, lr}
    mov     r0, #40
    ldr     r1, =0x03002000
    mov     r4, #5
1:  ldmia   r1, {r2, r3}
    mul     r5, r2, r4
    mla     r6, r3, r4, r5
    str     r6, [r1, #16]
    mov     r2, r2, lsl r4
    subs    r0, r0, #1
    bne     1b
    ldmfd   sp!, {r4-r6, lr}
    bx      lr
    .ltorg
r_arm2:
    stmfd   sp!, {r4-r7, lr}
    mov     r0, #40
    ldr     r1, =0x03002000
    mov     r4, #2
1:  tst     r0, #1
    addne   r2, r2, #1
    ldrbeq  r3, [r1, #3]
    strhne  r0, [r1, #6]
    ldr     r5, [r1, r4, lsl #2]
    movs    r6, r5, ror r4
    umull   r6, r7, r5, r0
    smlal   r6, r7, r5, r4
    bl      arm_leaf
    cmp     r0, #20
    bgt     2f
    add     r2, r2, r0
2:  subs    r0, r0, #1
    bne     1b
    ldmfd   sp!, {r4-r7, lr}
    bx      lr
arm_leaf:
    add     r3, r3, #1
    bx      lr
    .ltorg
@ 4-bit pixel plot (stack argument, MLA, register-shifted ops, EWRAM bytes)
r_plotw:
    stmfd   sp!, {r4, lr}
    mov     r0, #0
    mov     r1, #0
    ldr     r2, =0x03002300
    mov     r3, #16
    mov     r4, #4
    str     r4, [sp, #-4]!
    bl      r_plot
    add     sp, sp, #4
    ldmfd   sp!, {r4, lr}
    bx      lr
r_plot:
    stmfd   sp!, {r4-r11, lr}
    mov     r7, r1
    sub     sp, sp, #4
    ldr     r11, [sp, #40]
    ldr     r12, =plot_desc
    add     r11, r11, r7
    cmp     r7, r11
    ldr     r6, [r12]
    ldr     r1, [r12, #4]
    add     r5, r3, r0
    bcs     9f
    mov     r9, r0
    mov     r10, r2
    mov     r8, #240
    str     r1, [sp]
1:  cmp     r9, r5
    ldr     r1, [r10], #4
    bcs     8f
    ldr     r0, [sp]
    mov     r4, r7, lsl #2
    and     r4, r4, #28
    mov     r3, r7, lsr #3
    mla     r0, r3, r0, r4
    mov     r2, r9
    mov     r4, r0
2:  ands    lr, r1, #15
    beq     3f
    mov     r3, r2, lsr #1
    mov     r0, r2, lsr #3
    and     r3, r3, #3
    add     r3, r3, r0, lsl #5
    add     r3, r3, r4
    ldrb    r0, [r6, r3]
    mov     r12, r2, lsl #2
    and     r12, r12, #4
    and     r0, r0, r8, asr r12
    orr     r0, r0, lr, lsl r12
    strb    r0, [r6, r3]
3:  add     r2, r2, #1
    cmp     r5, r2
    mov     r1, r1, lsr #4
    bne     2b
8:  add     r7, r7, #1
    cmp     r11, r7
    bne     1b
9:  add     sp, sp, #4
    ldmfd   sp!, {r4-r11, lr}
    bx      lr
plot_desc:
    .word   0x02030000, 0x00000100
    .ltorg
    .align 2
ram_code_end:
