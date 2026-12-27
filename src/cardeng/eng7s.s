@ OpenDSi card engine, ARM7 side: entry points. Clean-room code.
    .syntax unified
    .arm
    .section .text.0, "ax"
    .global _start, sec_in, irq7
    .type sec_in, %function
    .global sec_out
    .type sec_out, %function
_start:
    b     idle                       @ +0: in place of the game's halt call (swi 6), entered in ARM state with BX
    b     spicb                      @ +4: the save chip's byte functions: r0 = the SDK's transfer record, r1 = kind | record offset << 4
    b     spin                       @ +8: in place of the game's wait call (swi 3): a thread that waits for the ARM9 must not stop the SD work
    b     sec7                       @ +12: from the start stub (boot7.s), once, with the DS BIOS on: decrypts the secure area of the ROM
    b     full7                      @ +16: from the game's "send a word to the ARM9" function when the queue is full; returns -2 like it
sec7:
    ldr   r2, =stk_top
    stmdb r2!, {r0, r1, r3-r12, lr}
    mov   r4, sp
    msr   cpsr_c, #0xD3              @ the supervisor stack as after the DS BIOS start (system calls)
    ldr   sp, =0x0380FFDC
    msr   cpsr_c, #0xDF
    mov   sp, r2
    ldr   r3, =secure
    mov   lr, pc
    bx    r3
    mov   r2, sp
    mov   sp, r4
    ldmia r2, {r0, r1, r3-r12, lr}
    bx    lr
@ One step of the SD work with interrupts off (some 10 us; one sector: some 50 us) on the engine's own stack. r0: 0 = nothing to do.
step1:
    mov   r12, #0x04000000
    ldr   r1, [r12, #0x208]
    mov   r2, #0
    str   r2, [r12, #0x208]
    ldr   r2, =stk_top
    stmdb r2!, {r1, sp, lr}
    mov   sp, r2
    ldr   r3, =step
    mov   lr, pc
    bx    r3
    ldmia sp, {r1, r2, lr}
    mov   sp, r2
    mov   r12, #0x04000000
    str   r1, [r12, #0x208]
    bx    lr
@ Both keep all registers: the BIOS calls do, and there are games that count on it (r1 after the wait call).
full7:
    mrs   r3, cpsr
    mov   r12, #0x04000000
    tst   r3, #0x80
    bne   1f
    ldr   r3, [r12, #0x208]
    tst   r3, #1
    bne   2f                         @ interrupts are on: irq_tick() runs
1:  ldr   r2, =stk_top
    stmdb r2!, {sp, lr}
    mov   sp, r2
    ldr   r3, =full_tick
    mov   lr, pc
    bx    r3
    ldmia sp, {r2, lr}
    mov   sp, r2
2:  mvn   r0, #1
    bx    lr
idle:
    push  {r0-r4, r12, lr}
1:  bl    step1
    cmp   r0, #0
    bne   1b
    mov   r4, #0x04000000            @ sleep, unless a request came just now (IME off: an interrupt still ends the sleep)
    ldr   r3, [r4, #0x208]
    push  {r3, r12}
    mov   r1, #0
    str   r1, [r4, #0x208]
    ldr   r1, =0x02FB0000
    ldr   r0, [r1]                   @ req
    ldr   r1, [r1, #0x20]            @ cur
    cmp   r0, r1
    swieq #0x060000
    pop   {r3, r12}
    str   r3, [r4, #0x208]
    pop   {r0-r4, r12, lr}
    bx    lr
@ Games also wait here between the bytes of the touch screen, in interrupt handlers: the way through without SD work must be short.
@ With interrupts off, and with nothing to do, only each 32nd call does a step.
spin:
    push  {r0-r3, r12, lr}
    ldr   r3, =spin_v
    ldmia r3, {r1, r2}               @ calls, pend
    add   r1, r1, #1
    str   r1, [r3]
    tst   r1, #31
    beq   2f
    mrs   r3, cpsr
    tst   r3, #0x80
    bne   1f
    cmp   r2, #0
    bne   2f
    ldr   r1, =0x02FB0000
    ldr   r2, [r1]                   @ req
    ldr   r1, [r1, #0x20]            @ cur
    cmp   r1, r2
    beq   1f
2:  bl    step1
    ldr   r3, =spin_v
    str   r0, [r3, #4]
1:  pop   {r0-r3, r12, lr}
    swi   #0x030000
    bx    lr
spicb:
    ldr   r3, =spi_cb
    bx    r3
@ The DS BIOS calls this through 0380FFDCh when the ARM7 program crashes (undefined instruction, jump to the reset vector): back to OpenDSi.
    .global crash7
    .type crash7, %function
crash7:
    mov   r12, #0x04000000
    str   r12, [r12, #0x208]         @ IME = 0 (bit 0)
    mov   r0, lr
    ldr   sp, =stk_top
    ldr   r3, =crash
    bx    r3
@ In front of the game's interrupt handler (IRQ mode, called by the BIOS): counts pictures, looks at the keys that leave the game.
irq7:
    push  {r4, lr}
    add   r0, sp, #8                 @ the BIOS's stack frame: r0-r3, r12, lr
    ldr   r3, =irq_tick
    mov   lr, pc
    bx    r3
    pop   {r4, lr}
    mov   r1, #0x04000000            @ nothing left (it was "card pulled out"): early games look for the bit for ever
    ldr   r0, [r1, #0x210]
    ldr   r1, [r1, #0x214]
    tst   r0, r1
    bxeq  lr
    ldr   r0, =old7
    ldr   r0, [r0]
    bx    r0
@ One sector from the controller's 32-bit FIFO. r0 = destination.
sec_in:
    push  {r4-r10}
    ldr   r12, =0x0400490C
    mov   r10, #16
1:  ldr   r1, [r12]
    ldr   r2, [r12]
    ldr   r3, [r12]
    ldr   r4, [r12]
    ldr   r5, [r12]
    ldr   r6, [r12]
    ldr   r7, [r12]
    ldr   r8, [r12]
    stmia r0!, {r1-r8}
    subs  r10, r10, #1
    bne   1b
    pop   {r4-r10}
    bx    lr
@ One sector to the FIFO. r0 = source.
sec_out:
    push  {r4-r10}
    ldr   r12, =0x0400490C
    mov   r10, #16
1:  ldmia r0!, {r1-r8}
    str   r1, [r12]
    str   r2, [r12]
    str   r3, [r12]
    str   r4, [r12]
    str   r5, [r12]
    str   r6, [r12]
    str   r7, [r12]
    str   r8, [r12]
    subs  r10, r10, #1
    bne   1b
    pop   {r4-r10}
    bx    lr
    .ltorg
    .bss
    .balign 4
spin_v:
    .space 8                         @ calls, pend: the last step left work
    .align 3
    .space 1024
stk_top:
