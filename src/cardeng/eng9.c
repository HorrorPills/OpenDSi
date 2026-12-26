// OpenDSi card engine, ARM9 side: one 512-byte page of the ROM to the game. Entered from nds_eng9.s with the ROM address (512 aligned) and the destination.
#include "card.h"
#define MAP ((uint16_t *)CARD_MAP)
#define PICS 2800u
typedef struct {
    uint32_t have[CARD_SLOTS][2];                                                    // which of the 64 sectors of a slot are there
    uint16_t owner[CARD_SLOTS]; uint8_t used[CARD_SLOTS];
    uint32_t pic_pc[PICS]; uint16_t pic_w[PICS];                                     // test runs: per picture, where the game was at the start of the vertical blank, and how many screen lines it waited for the card since the last one
} w9_t;
_Static_assert(sizeof(w9_t) <= 0x8000, "CARD_W9");
#define W ((w9_t *)CARD_W9)
static uint32_t hand, seq, lastp;
// The request in work: slot, first sector, sectors, of these known to be there; the length of its first SD command (then PIECE).
static struct { uint32_t live, k, s, n, d, c1; } F;
#define PIECE 16u
static inline void dc_inval(uint32_t a) { __asm__ volatile("mcr p15, 0, %0, c7, c6, 1" :: "r"(a)); }
static inline void dc_clean(uint32_t a) { __asm__ volatile("mcr p15, 0, %0, c7, c10, 1" :: "r"(a)); }
static inline void drain(void) { __asm__ volatile("mcr p15, 0, %0, c7, c10, 4" :: "r"(0)); }
static void next(void) { if (++hand == CARD_SLOTS_A) hand += SH->kslots; if (hand == CARD_SLOTS) hand = 0; }   // the kept program has the first slots of the upper part
static __attribute__((noinline)) uint32_t slot_for(uint32_t b)
{
    while (W->used[hand] || (F.live && hand == F.k)) { W->used[hand] = 0; next(); }        // second chance; not the one the ARM7 writes to
    uint32_t k = hand, a = CARD_SLOT(k);
    next();
    if (W->owner[k]) MAP[W->owner[k]] = 0;
    W->owner[k] = (uint16_t)b; MAP[b] = (uint16_t)(k + 1); W->have[k][0] = W->have[k][1] = 0;
    for (uint32_t x = a; x < a + CARD_BLK; x += 32) dc_inval(x);                     // the ARM7 writes there: no old lines (never written by this CPU)
    return k + 1;
}
static uint32_t wlines;
#define VC (*(volatile uint16_t *)0x04000006)
static void settle(uint32_t p)                                                       // p sectors of the request in work are there
{
    if (p > F.n) p = F.n;
    for (; F.d < p; F.d++) { uint32_t s = F.s + F.d; W->have[F.k][s >> 5] |= 1u << (s & 31); }
    if (F.d == F.n) F.live = 0;
}
static uint32_t progress(void) { dc_inval((uint32_t)(uintptr_t)&SH->cur); return SH->cur == seq ? SH->prog : 0; }
static void wait(uint32_t sectors)                                                   // 0: until the ARM7 has taken the request
{
    uint32_t t0 = VC, v;
    for (;;) {
        dc_inval((uint32_t)(uintptr_t)&SH->cur);
        if (SH->cur == seq && SH->prog >= sectors) break;
        for (volatile uint32_t d = 0; d < 32; d++) { }
    }
    v = VC; wlines += v >= t0 ? v - t0 : v + 263 - t0;
}
// A read costs 0.4 ms for the start and 0.06 ms per sector (measured on the console), and a command cannot be stopped. So the wanted sector comes first, with a short
// command if the game jumps around; then the rest of the block in pieces: a new request ends that.
static void ask(uint32_t k, uint32_t b, uint32_t s, uint32_t c1)
{
    SH->sector = b * (CARD_BLK / 512) + s; SH->dst = CARD_SLOT(k) + s * 512; SH->count = (64 - s) | c1 << 8 | PIECE << 16; SH->req = ++seq;
    dc_clean((uint32_t)(uintptr_t)&SH->req); drain();
    *(volatile uint16_t *)0x04000180 |= 0x2000;                                      // wakes the ARM7
    if (F.live) { wait(0); dc_inval((uint32_t)(uintptr_t)&SH->fin); settle(SH->fin); }
    F.live = 1; F.k = k; F.s = s; F.n = 64 - s; F.d = 0; F.c1 = c1;
}
static __attribute__((noinline)) uint32_t fetch(uint32_t k, uint32_t b, uint32_t s, uint32_t follow)    // k: slot + 1 or 0; returns it when sector s is there
{
    if (F.live) {
        settle(progress());
        if (k && (W->have[k - 1][s >> 5] >> (s & 31) & 1)) return k;
        if (F.live && k && F.k == k - 1 && s >= F.s) {                               // it comes with the command that runs now
            uint32_t e = F.c1;
            while (e <= F.d) e += PIECE;
            if (s - F.s < e) { wait(s - F.s + 1); settle(progress()); return k; }
        }
    }
    if (!k) k = slot_for(b);
    ask(k - 1, b, s, follow ? 64 : 8);
    wait(1); settle(progress());
    return k;
}
// ---- test runs only: at the end a picture of the main screen (display capture) and the memory of the sub screen ----
extern void irq9(void); uint32_t old9;
#define R16(a) (*(volatile uint16_t *)(a))
#define R32(a) (*(volatile uint32_t *)(a))
#define R8(a)  (*(volatile uint8_t *)(a))
static uint32_t *cp(uint32_t *d, uint32_t s, uint32_t n) { for (n /= 4; n; n--, s += 4) *d++ = R32(s); return d; }
static uint32_t sum(uint32_t s, uint32_t n) { uint32_t h = 1; for (n /= 64; n; n--, s += 64) h = h * 33 + R32(s); return h; }
// The way out (ARM7: leave()): the restart keeps hardware state, and the ARM7 cannot reach this CPU's. Clears it and stays here.
static void clean9(void)
{
    R32(0x04000208) = 0; R32(0x04000210) = 0; R16(0x04000004) = 0; R16(0x04000132) = 0;
    for (uint32_t i = 0; i < 4; i++) { R32(0x040000B8 + i * 12) = 0; R32(0x04000100 + i * 4) = 0; }
    R32(0x04000064) = 0; R32(0x04000600) = 0x8000;                                   // capture off; no 3D command interrupt
    R16(0x04000180) = 0; R16(0x04000184) = 0xC408; R16(0x04000184) = 0;
    R32(0x04000214) = ~0u;
    SH->p0[1] = 3; dc_clean((uint32_t)(uintptr_t)&SH->p0[1]); drain();
    for (;;) { }
}
// The DS BIOS jumps to the address in 027FFD9Ch when the program on this CPU crashes (undefined instruction, access to a forbidden address). It has put its control register,
// the program status, r12 and the address below that word. The registers go into the note (card.h); the ARM7 writes it to the card and restarts the console.
#define VEC9 0x027FFD9Cu
__attribute__((used)) void crash9_c(void)
{
    for (uint32_t i = 0; i < 4; i++) BOX->bios[i] = R32(VEC9 - 16 + i * 4);
    const uint32_t *s = (const uint32_t *)(uintptr_t)(BOX->sp & ~3u); uint32_t n = 0;
    if ((BOX->sp >> 24) - 1 < 2) for (uint32_t i = 0; i < 160 && n < 24 && (uint32_t)(uintptr_t)(s + i) < 0x027FF000; i++) if (s[i] - 0x01FF8000 < 0x408000) BOX->stack[n++] = s[i];
    BOX->mark9 = BOX_MAGIC;
    for (uint32_t a = (uint32_t)(uintptr_t)&BOX->mark9, e = a + 256; a < e; a += 32) dc_clean(a);
    drain();
    for (;;) { dc_inval((uint32_t)(uintptr_t)&SH->shot); if (SH->shot == 3) clean9(); }
}
__attribute__((naked, used)) void crash9(void)
{
    __asm__("ldr r12, =0x02FB7A84\n stmia r12!, {r0-r11}\n msr cpsr_c, #0xDF\n str sp, [r12]\n str lr, [r12, #4]\n ldr sp, =0x02F9FFF0\n b crash9_c\n .ltorg");
}
static inline uint32_t empty(uint32_t e) { uint32_t c = R32(e), b = R16(e + 0x6C); return !(c >> 16 & 3) || c & 0x80 || !(c & 0x1F00) || ((b >> 14) - 1 < 2 && (b & 31) >= 16); }
__attribute__((used)) void irq9_c(const uint32_t *bios)                                 // the BIOS's stack frame: r0-r3, r12, lr
{
    dc_inval((uint32_t)(uintptr_t)&SH->shot);
    if (SH->shot == 3) clean9();
    if (R32(VEC9) != (uint32_t)(uintptr_t)crash9) { R32(VEC9) = (uint32_t)(uintptr_t)crash9; dc_clean(VEC9); drain(); }
    SH->p0[2] = bios[5];
    static uint32_t blank;                                                           // both screens off, white, black or without any layer
    if (!empty(0x04000000) || !empty(0x04001000)) blank = 0;
    else if (++blank == (SH->test == 906 ? 500u : 1200u) && !BOX->mark9) { BOX->mark9 = BOX_WHITE; BOX->bios[0] = R32(0x04000000); BOX->bios[1] = R32(0x04001000); dc_clean((uint32_t)(uintptr_t)&BOX->mark9); dc_clean((uint32_t)(uintptr_t)&BOX->bios[1]); drain(); }
    if (SH->test == 904 && SH->vbl9 == 300) __asm__ volatile(".word 0xE7F000F0");       // tests: a crash, a freeze
    if (SH->test == 906 && SH->vbl9 > 200) { R32(0x04000000) = 0; R32(0x04001000) = 0; }
    if (SH->test == 905 && SH->vbl9 == 200) for (;;) { }
    if (SH->log_exts) {                                                              // where the game was at the start of the vertical blank, and when
        uint32_t *q = (uint32_t *)CARD_REC9 + (SH->vbl9 & (CARD_REC_N - 1)) * 4;
        q[0] = bios[5]; q[1] = R16(0x04000006) | (uint32_t)R16(0x04000100) << 16; q[2] = R32(0x04000600); q[3] = R32(0x04000604);
        dc_clean((uint32_t)(uintptr_t)q); SH->vbl9++; dc_clean((uint32_t)(uintptr_t)&SH->vbl9); drain();
        return;
    }
    if (!SH->test) { SH->vbl9++; dc_clean((uint32_t)(uintptr_t)&SH->vbl9); drain(); return; }   // T253: the ARM7 looks at it
    if (SH->vbl9 < PICS) { W->pic_pc[SH->vbl9] = bios[5]; W->pic_w[SH->vbl9] = (uint16_t)wlines; wlines = 0; }
    SH->vbl9++; dc_clean((uint32_t)(uintptr_t)&SH->vbl9); drain();
    static uint32_t done;
    if (SH->shot != 1 || done) return;
    uint32_t *d = (uint32_t *)CARD_SHOT, *e = (uint32_t *)(CARD_SHOT + CARD_SHOT_N), cnt = R32(0x04000000);
    for (uint32_t *q = d; q < e; q++) *q = 0;
    d = cp(d, 0x04000000, 0x60); d = cp(d, 0x04001000, 0x60); *d++ = R32(0x04000304); *d++ = __builtin_return_address(0) ? R32(0x04000214) : 0;
    d = cp((uint32_t *)(CARD_SHOT + 0x100), 0x05000000, 0x800);
    d = cp((uint32_t *)(CARD_SHOT + 0x900), 0x07000000, 0x800);
    d = cp((uint32_t *)(CARD_SHOT + 0x20000), 0x06200000, 0x20000);
    d = cp((uint32_t *)(CARD_SHOT + 0x40000), 0x06600000, 0x20000);
    uint32_t bank;
    if ((cnt >> 16 & 3) == 2) { bank = cnt >> 18 & 3; R8(0x04000240 + bank) = 0x80; }     // shows a VRAM bank: that is the picture
    else {
        uint32_t s0 = sum(0x06000000, 0x80000) + sum(0x06400000, 0x40000);
        for (bank = 3; bank; bank--) { R8(0x04000240 + bank) = 0x80; if (sum(0x06000000, 0x80000) + sum(0x06400000, 0x40000) == s0) break; }
        R8(0x04000240 + bank) = 0x80;
        for (uint32_t n = 0; n < 400000 && R16(0x04000006) != 200; n++) { }            // all waits here end by themselves: a stopped ARM9 can stop the ARM7 too
        R32(0x04000064) = 0x80000000u | 3u << 20 | bank << 16 | 16;
        for (uint32_t n = 0; n < 800000 && (R32(0x04000064) & 0x80000000u); n++) { }
    }
    cp((uint32_t *)(CARD_SHOT + 0x1000), 0x06800000 + bank * 0x20000, 0x18000);
    *(uint32_t *)(CARD_SHOT + 0xFC) = 0x100 | bank;
    for (uint32_t i = 0; i < PICS; i++) { ((uint32_t *)(CARD_SHOT + 0x19000))[i] = W->pic_pc[i]; ((uint16_t *)(CARD_SHOT + 0x19000 + PICS * 4))[i] = W->pic_w[i]; }
    for (uint32_t a = CARD_SHOT; a < CARD_SHOT + CARD_SHOT_N; a += 32) dc_clean(a);
    dc_inval((uint32_t)(uintptr_t)&SH->shot);
    SH->p0[0] = 2; dc_clean((uint32_t)(uintptr_t)&SH->p0[0]); drain();              // and on with the game: the ARM7 can be in an interrupt handler that waits for it
    done = 1;
}
__asm__(".arm\nirq9: mov r1, #0x04000000\n ldr r0, [r1, #0x214]\n tst r0, #1\n beq 2f\n push {r4, lr}\n add r0, sp, #8\n bl irq9_c\n pop {r4, lr}\n2: ldr r0, 1f\n ldr pc, [r0]\n1: .word old9\n");
static void hook9(void)
{
    uint32_t v;
    __asm__ volatile("mrc p15, 0, %0, c9, c1, 0" : "=r"(v));
    v = (v & ~0xFFFu) + 0x3FFC;
    if (R32(v) == (uint32_t)(uintptr_t)irq9) return;
    old9 = R32(v); dc_clean((uint32_t)(uintptr_t)&old9); drain(); R32(v) = (uint32_t)(uintptr_t)irq9;
}
__attribute__((section(".text.0"), naked, used)) void entry(void) { __asm__("b page\n b raw\n b dma"); }   // +0, +4, +8
__attribute__((used)) void page(uint32_t rom, uint32_t *dst)
{
    hook9();
#ifdef PGLOG
    R32(0x04004F00) = rom | 1; uint32_t *dst0 = dst;                                 // test build: the emulator writes these to a file (what came out of each call)
#endif
    if ((uint32_t)(uintptr_t)dst < 0x01000000) return;                               // a game reads to address 0: the card DMA writes nowhere there, the CPU would write the game's ITCM
    uint32_t b = rom / CARD_BLK, off = rom & (CARD_BLK - 1), x = off / 512, s = b < CARD_BLKS ? MAP[b] : 0, follow = rom / 512 == lastp + 1;
    lastp = rom / 512;
    if (!s || !(W->have[s - 1][x >> 5] >> (x & 31) & 1)) s = fetch(s, b < CARD_BLKS ? b : CARD_BLKS - 1, x, follow);
    W->used[s - 1] = 1;
    const uint32_t *p = (const uint32_t *)(uintptr_t)(CARD_SLOT(s - 1) + off), *e = p + 128;
    __asm__ volatile("1: ldmia %0!, {r2-r6, r8, r9, r12}\n stmia %1!, {r2-r6, r8, r9, r12}\n cmp %0, %2\n bne 1b"
                     : "+r"(p), "+r"(dst) : "r"(e) : "r2", "r3", "r4", "r5", "r6", "r8", "r9", "r12", "cc", "memory");
    // The card DMA writes to RAM; this copy is in the data cache. Out with it: the ARM7 (sound data), DMA and the instruction fetch read RAM.
    for (uint32_t a = ((uint32_t)(uintptr_t)dst - 512) & ~31u; a < (uint32_t)(uintptr_t)dst; a += 32) dc_clean(a);
    drain();
#ifdef PGLOG
    uint32_t h = 1; for (uint32_t i = 0; i < 128; i++) h = h * 33 + dst0[i];
    R32(0x04004F00) = h << 1;
#endif
}
// The SDK's direct reader (address, destination, length; words): goes around the card library.
__attribute__((used)) void raw(uint32_t rom, uint32_t *dst, int32_t len)
{
    uint32_t b[128];
    // The SDK's soft reset loads the program again from the card (all but its first 16 KB): it gets the patched one that the loader has kept.
    // The program is unpacked here: with the last part of the packed size comes the rest of the real size.
    for (uint32_t k = 0; k < 2 && len > 0; k++) {
        uint32_t s = k ? SH->k7 : SH->k9, o = rom - (k ? SH->k7_off : SH->k9_off), z = k ? SH->k7_size : SH->k9_size;
        if (!s || o >= z) continue;
        uint32_t e = o + (uint32_t)len >= z ? (k ? z : SH->k9_n) : o + (uint32_t)len;
        for (; o < e; o += 4, dst++) { *dst = R32(s + o); dc_clean((uint32_t)(uintptr_t)dst); }
        drain(); return;
    }
    while (len > 0) {
        uint32_t o = rom & 0x1FC, n = 512 - o;
        page((rom & ~0x1FFu) < 0x8000 ? 0x8000 : rom & ~0x1FFu, b);
        if (n > (uint32_t)len) n = ((uint32_t)len + 3) & ~3u;
        for (uint32_t i = 0; i < n / 4; i++) *dst++ = b[o / 4 + i];
        rom += n; len -= (int32_t)n;
    }
}
// In place of the SDK's "start a card DMA" function; says "no DMA possible" (0), so that the CPU read does the work in the card thread.
// With a card the end of a DMA read is an interrupt, and the game's end function runs inside it: no other thread can run between its steps. Some games
// need that (Tony Hawk's American Sk8land gives the card lock back and takes it again there). So: where the card would have used DMA,
// the end function gets a small function before it that changes to the interrupt mode.
#define ENDS 8u
uint32_t ends[ENDS]; extern uint32_t end_fn[ENDS][2];
__attribute__((used)) uint32_t dma(uint32_t *ctx, uint32_t o)                            // o: byte offset of the destination | that of the end function << 8 | alignment mask << 16
{
    static uint32_t n;
    uint32_t d = (o & 0xFF) / 4, *cb = ctx + (o >> 8 & 0xFF) / 4, src = ctx[d - 1], dst = ctx[d], len = ctx[d + 1], tc;
    if (!*cb || (*cb >> 16) == (CARD_ENG9 >> 16) || ctx[d + 2] > 3 || (dst & (o >> 16)) || !len || ((src | len) & 511)) return 0;
    __asm__ volatile("mrc p15, 0, %0, c9, c1, 0" : "=r"(tc));
    tc &= ~0xFFFu;
    if ((dst < 0x02000000 && dst + len > 0x01FF8000) || (dst < tc + 0x4000 && dst + len > tc)) return 0;    // the DMA does not see the TCMs
    ends[n] = *cb; *cb = (uint32_t)(uintptr_t)end_fn[n]; n = (n + 1) % ENDS;             // more than one: a second read can start before the first end function runs
    return 0;
}
__asm__(".arm\n.balign 4\nend_fn:\n.set k, 0\n.rept 8\n ldr r1, 2f + 4 * k\n b 1f\n.set k, k + 1\n.endr\n"
        "1: mrs r2, cpsr\n and r3, r2, #0x1F\n cmp r3, #0x12\n ldr r1, [r1]\n bxeq r1\n"
        " push {r4, lr}\n mov r4, r2\n msr cpsr_c, #0x92\n blx r1\n msr cpsr_c, r4\n pop {r4, pc}\n"
        "2:\n.set k, 0\n.rept 8\n .word ends + 4 * k\n.set k, k + 1\n.endr\n");
