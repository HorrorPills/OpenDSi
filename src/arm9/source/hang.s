@ OpenDSi hang reporter entry. Clean-room code.
@ The watchdog IRQ writes this address into the BIOS IRQ frame. When the IRQ
@ returns, the CPU arrives here in the mode and state of the hung code, with
@ R0-R12, SP, and LR of the hung code. We store them and call C.
    .syntax unified
    .text

    .balign 4
    .thumb
    .global hang_entry_thumb
    .type hang_entry_thumb, %function
hang_entry_thumb:
    bx    pc                    @ to ARM state at the next word
    nop

    .arm
    .global hang_entry_arm
    .type hang_entry_arm, %function
hang_entry_arm:
    stmfd sp!, {r0-r12, lr}     @ 14 words: R0-R12, LR
    mov   r0, sp                @ arg0: pointer to the saved words
    add   r1, sp, #56           @ arg1: SP of the hung code
    ldr   r2, =hang_report
    blx   r2
1:  b     1b
    .ltorg
