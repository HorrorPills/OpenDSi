@ OpenDSi stress ROM: ARM code in IWRAM (own code).
    .syntax unified
    .section .iwram.mix, "ax", %progbits
    .arm

@ void mix_plain(const struct chan *c, s32 *acc, int n)
@ chan: { const s8 *data; u32 pos; u32 step; u32 lenfx; s32 vol; }  (pos, step, lenfx: 20.12)
@ acc[i] += interpolated sample * vol, linear interpolation, looped sample.
    .global mix_plain
mix_plain:
    stmfd   sp!, {r4-r11, lr}
    ldmia   r0, {r3, r4, r5, r6, r7}    @ data, pos, step, lenfx, vol
1:  mov     r8, r4, lsr #12             @ idx
    ldrsb   r9, [r3, r8]!
    ldrsb   r10, [r3, #1]
    sub     r3, r3, r8
    sub     r10, r10, r9
    mov     r11, r4, lsl #20
    mov     r11, r11, lsr #20           @ frac
    mul     r10, r11, r10
    add     r9, r9, r10, asr #12
    ldr     r10, [r1]
    mla     r10, r9, r7, r10
    str     r10, [r1], #4
    add     r4, r4, r5
    cmp     r4, r6
    subhs   r4, r4, r6
    subs    r2, r2, #1
    bgt     1b
    str     r4, [r0, #4]
    ldmfd   sp!, {r4-r11, lr}
    bx      lr

@ void mix_patched(const struct chan *c, s32 *acc, int n, int mode)
@ The same loop with two instruction words patched for the channel mode
@ before it runs (self-modifying code, as some romhack mixers do):
@ mode 0: signed samples, mode 1: signed at half volume, mode 2: unsigned samples.
    .global mix_patched
mix_patched:
    stmfd   sp!, {r4-r11, lr}
    adr     r8, mp_templates
    add     r8, r8, r3, lsl #3
    ldmia   r8, {r9, r10}
    adr     r8, mp_slot
    stmia   r8, {r9, r10}               @ patch the loop
    ldmia   r0, {r3, r4, r5, r6, r7}
mp_loop:
    mov     r8, r4, lsr #12
mp_slot:
    ldrsb   r9, [r3, r8]                @ patched: sample fetch
    mov     r9, r9                      @ patched: sample scale
    ldr     r10, [r1]
    mla     r10, r9, r7, r10
    str     r10, [r1], #4
    add     r4, r4, r5
    cmp     r4, r6
    subhs   r4, r4, r6
    subs    r2, r2, #1
    bgt     mp_loop
    str     r4, [r0, #4]
    ldr     r8, mp_count                @ a counter next to the code (changes every call)
    add     r8, r8, #1
    str     r8, mp_count
    ldmfd   sp!, {r4-r11, lr}
    b       mp_exit
mp_count:
    .word   0
mp_exit:
    bx      lr
mp_templates:
    ldrsb   r9, [r3, r8]
    mov     r9, r9
    ldrsb   r9, [r3, r8]
    mov     r9, r9, asr #1
    ldrb    r9, [r3, r8]
    sub     r9, r9, #128

@ u32 arm_leaf(u32 a, u32 b): a small ARM function called from Thumb code
@ through an interworking veneer (mode switch both ways).
    .global arm_leaf
arm_leaf:
    eor     r0, r0, r1, ror #7
    add     r0, r0, r0, lsl #3
    eor     r0, r0, r0, lsr #11
    bx      lr

@ u8 flash_read(const volatile u8 *p): Thumb, in IWRAM (the save library
@ reads Flash from code outside ROM).
    .thumb
    .global flash_read
    .thumb_func
flash_read:
    ldrb    r0, [r0]
    bx      lr
