@ T96: fast GBA memory accesses. Translated code reads and writes the GBA IWRAM / EWRAM with LDRT / STRT (B):
@ the MPU gives user permission only to these two ranges (xlate.c fm_begin). Each other address gives a data
@ abort before the access. fm_fault (xlate.c) then changes the site to the stub call and continues there.
@ CP15 c1 bit 13 = 0 during a GBA run: these vectors (ITCM offset 0) are used. All but the data abort go to the BIOS.
    .arm
    .cpu arm946e-s
    .section .vectors,"ax",%progbits
    .global fm_vectors
fm_vectors:
    ldr pc, [pc, #24]
    ldr pc, [pc, #24]
    ldr pc, [pc, #24]
    ldr pc, [pc, #24]
    ldr pc, [pc, #24]
    ldr pc, [pc, #24]
    ldr pc, [pc, #24]
    ldr pc, [pc, #24]
    .word 0xFFFF0000, 0xFFFF0004, 0xFFFF0008, 0xFFFF000C
    .word fm_dabt
    .word 0xFFFF0014, 0xFFFF0018, 0xFFFF001C
fm_dabt:                                @ abort mode, IRQ off, lr = the access + 8
    ldr sp, =fm_stack + 1024
    stmfd sp!, {r0-r12, lr}
    mov r0, sp
    ldr r1, =fm_fault
    blx r1                              @ r0 = address to continue at, 0: not ours
    cmp r0, #0
    beq 1f
    str r0, [sp, #52]
    ldmfd sp!, {r0-r12, pc}^
1:  ldmfd sp!, {r0-r12, lr}
    ldr pc, =0xFFFF0010                 @ a real crash: the BIOS path (crash.c)
    .ltorg

    .section .late9,"ax",%progbits
    .align 2
    .global fm_probe
    .global fm_probe_at
fm_probe:                               @ r0 = address: the self-test's access
fm_probe_at:
    ldrt r1, [r0], #0
    bx lr
    .align 5
    .global fm_stack
fm_stack:
    .space 1024
