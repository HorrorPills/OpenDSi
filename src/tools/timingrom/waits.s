@ OpenDSi timer-wait test ROM (clean-room): the delay loop
@   ldrh r3,[r4] ; cmp r3,#k ; bls/blo back
@ on every timer, prescaler and several k/reload values, in ROM (prefetch) and
@ IWRAM, without interrupts, with an HBlank IRQ per line, and with a fast
@ timer IRQ plus HBlank DMA reading the counter. The IRQ handler hashes the
@ interrupted r3, flags and address; after each wait a free-running timer
@ is hashed. Results at IWRAM 0x03000000.. ; marker 0x600DF00D at 0x030000FC.
@ The interpreter's wait skip must give the same state with and without it.

    .syntax unified
    .section .text
    .global _start
    .arm
_start:
    b       reset
    .space  0xC0 - 4

reset:
    msr     cpsr_c, #0xD2           @ IRQ mode, I off
    ldr     sp, =0x03007FA0
    msr     cpsr_c, #0x1F           @ system mode, IRQs on
    ldr     sp, =0x03007F00
    mov     r0, #0x04000000
    add     r1, r0, #0x200
    ldr     r2, =0x4317             @ WAITCNT: WS0 3,1 + prefetch
    strh    r2, [r1, #4]
    ldr     r0, =irq_handler
    ldr     r1, =0x03007FFC
    str     r0, [r1]
    ldr     r0, =main + 1
    bx      r0

irq_handler:
    mov     r0, #0x04000000
    add     r0, r0, #0x200
    ldrh    r1, [r0, #2]            @ IF
    strh    r1, [r0, #2]            @ acknowledge
    ldr     r2, [sp, #12]           @ interrupted r3 (BIOS stub frame)
    ldr     r3, [sp, #20]           @ interrupted address + 4
    mrs     r12, spsr
    ldr     r0, =0x03000800
    ldr     r1, [r0]
    add     r1, r2, r1, ror #7
    eor     r1, r1, r3
    add     r1, r1, r12, ror #3
    str     r1, [r0]
    ldr     r2, [r0, #4]
    add     r2, r2, #1              @ IRQ count
    str     r2, [r0, #4]
    bx      lr

    .ltorg

@ ---- the wait loops: r4 = &TMxCNT_L, r5 = reload, r6 = control ----
.macro waitfn name, imm, cc
    .thumb_func
\name:
    movs    r2, #0
    strh    r2, [r4, #2]
    strh    r5, [r4, #0]
    strh    r6, [r4, #2]
1:  ldrh    r3, [r4, #0]
    cmp     r3, #\imm
    b\cc    1b
    bx      lr
.endm

    .thumb
    .align 2
wait_code:
    waitfn  w0l, 0, ls
    waitfn  w1l, 1, ls
    waitfn  w31l, 31, ls
    waitfn  w200l, 200, ls
    waitfn  w255l, 255, ls
    waitfn  w1c, 1, cc
    waitfn  w31c, 31, cc
    waitfn  w200c, 200, cc
    .align 2
wait_code_end:

    .equ    NWAIT, 8

    .thumb_func
main:
    ldr     r0, =wait_code          @ IWRAM copy of the loops at 0x03001000
    ldr     r1, =wait_code_end
    ldr     r2, =0x03001000
1:  ldr     r3, [r0]
    str     r3, [r2]
    adds    r0, #4
    adds    r2, #4
    cmp     r0, r1
    blo     1b
    movs    r7, #0                  @ pass 0, 1, 2
pass:
    ldr     r0, =0x04000200
    movs    r1, #0
    strh    r1, [r0, #8]            @ IME off
    ldr     r0, =0x04000004
    strh    r1, [r0]                @ DISPSTAT: no IRQs
    ldr     r0, =0x040000B0
    strh    r1, [r0, #10]           @ DMA0 off
    cmp     r7, #1
    blo     pass_go
    ldr     r0, =0x04000004
    movs    r1, #0x18
    strh    r1, [r0]                @ VBlank + HBlank IRQ
    ldr     r0, =0x04000200
    movs    r1, #3
    strh    r1, [r0, #0]            @ IE
    movs    r1, #1
    strh    r1, [r0, #8]            @ IME
pass_go:
    movs    r0, #0                  @ timer n
    mov     r8, r0
tmloop:
    mov     r0, r8                  @ free-running reference timer (n + 2) % 4
    adds    r0, #2
    movs    r1, #3
    ands    r0, r1
    lsls    r0, r0, #2
    ldr     r1, =0x04000100
    adds    r1, r0, r1
    mov     r9, r1
    movs    r2, #0
    strh    r2, [r1, #2]
    strh    r2, [r1, #0]
    movs    r2, #0x80
    strh    r2, [r1, #2]
    cmp     r7, #2
    bne     no_irqtimer
    mov     r0, r8                  @ pass 2: timer (n + 1) % 4 overflows every 700 cycles with IRQ
    adds    r0, #1
    movs    r1, #3
    ands    r0, r1
    push    {r0}
    lsls    r0, r0, #2
    ldr     r1, =0x04000100
    adds    r1, r0, r1
    movs    r2, #0
    strh    r2, [r1, #2]
    ldr     r2, =0x10000 - 700
    strh    r2, [r1, #0]
    movs    r2, #0xC0
    strh    r2, [r1, #2]
    pop     {r0}
    movs    r2, #8
    lsls    r2, r0                  @ IE bit 3 + timer
    movs    r1, #3
    orrs    r2, r1
    ldr     r1, =0x04000200
    strh    r2, [r1, #0]
    mov     r0, r8                  @ HBlank DMA0: the counter under test -> EWRAM
    lsls    r0, r0, #2
    ldr     r1, =0x04000100
    adds    r1, r0, r1
    ldr     r0, =0x040000B0
    movs    r2, #0
    strh    r2, [r0, #10]           @ off first: the enable edge latches the addresses
    str     r1, [r0]
    ldr     r1, =0x02030000
    str     r1, [r0, #4]
    ldr     r1, =0xA3000001         @ enable, HBlank, repeat, 16-bit, dest increment, source fixed
    str     r1, [r0, #8]
no_irqtimer:
    mov     r0, r8
    lsls    r0, r0, #2
    ldr     r4, =0x04000100
    adds    r4, r0, r4              @ r4 = timer under test
    movs    r0, #0                  @ prescaler 0..3
    mov     r10, r0
psloop:
    mov     r0, r10
    movs    r6, #0x80
    orrs    r6, r0
    movs    r0, #0                  @ reload set 0..2
    mov     r11, r0
rlloop:
    mov     r0, r11
    lsls    r0, r0, #2
    ldr     r1, =reloads
    ldr     r5, [r1, r0]
    movs    r0, #0                  @ wait function 0..NWAIT-1
    mov     r12, r0
fnloop:
    mov     r0, r12
    lsls    r0, r0, #2
    ldr     r1, =waits
    ldr     r0, [r1, r0]
    push    {r0}
    mov     r1, r12                 @ odd ones from IWRAM
    movs    r2, #1
    tst     r1, r2
    beq     1f
    pop     {r0}
    ldr     r1, =wait_code
    subs    r0, r0, r1
    ldr     r1, =0x03001000
    adds    r0, r0, r1
    push    {r0}
1:  pop     {r0}
    bl      call_r0
    mov     r0, r9                  @ hash: reference timer, r3, VCOUNT
    ldrh    r1, [r0]
    ldr     r0, =0x04000006
    ldrh    r2, [r0]
    ldr     r0, =0x03000000
    ldr     r5, [r0]
    movs    r6, #5
    rors    r5, r6
    adds    r5, r5, r1
    eors    r5, r2
    adds    r5, r5, r3
    str     r5, [r0]
    ldr     r6, [r0, #4]
    adds    r6, #1
    str     r6, [r0, #4]            @ waits done
    mov     r0, r11                 @ restore r5 (reload), r6 (control)
    lsls    r0, r0, #2
    ldr     r1, =reloads
    ldr     r5, [r1, r0]
    mov     r0, r10
    movs    r6, #0x80
    orrs    r6, r0
    mov     r0, r12
    adds    r0, #1
    mov     r12, r0
    cmp     r0, #NWAIT
    blo     fnloop
    mov     r0, r11
    adds    r0, #1
    mov     r11, r0
    cmp     r0, #3
    blo     rlloop
    mov     r0, r10
    adds    r0, #1
    mov     r10, r0
    cmp     r0, #4
    blo     psloop
    movs    r0, #0
    strh    r0, [r4, #2]            @ stop the timer under test
    mov     r0, r8
    adds    r0, #1
    mov     r8, r0
    cmp     r0, #4
    bhs     tmdone
    b       tmloop
tmdone:
    adds    r7, #1
    cmp     r7, #3
    bhs     done
    b       pass
done:
    ldr     r0, =0x04000200
    movs    r1, #0
    strh    r1, [r0, #8]
    ldr     r0, =0x030000FC
    ldr     r1, =0x600DF00D
    str     r1, [r0]
1:  b       1b

    .thumb_func
call_r0:
    bx      r0

    .ltorg
    .align 2
reloads:
    .word 0, 5, 0xFFF0
waits:
    .word w0l + 1, w1l + 1, w31l + 1, w200l + 1, w255l + 1, w1c + 1, w31c + 1, w200c + 1
