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
static void next(void) { if (++hand == CARD_SLOTS_A) hand += SH->kslots; if (hand >= SH->slots) hand = 0; }   // the kept program has the first slots of the upper part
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
// T363: how many sectors of slot k from s on are not there yet: a request never writes over a sector that the game can have (a checksum error would damage it)
// (the request in work can still deliver until the ARM7 takes the new one: stop before its first sector too)
static uint32_t gap(uint32_t k, uint32_t s)
{
    uint32_t n = 1, e = F.live && F.k == k && F.s > s ? F.s : 64;
    while (s + n < e && !(W->have[k][(s + n) >> 5] >> ((s + n) & 31) & 1)) n++;
    return n;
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
    uint32_t n = gap(k, s);
    SH->sector = b * (CARD_BLK / 512) + s; SH->dst = CARD_SLOT(k) + s * 512; SH->count = n | c1 << 8 | PIECE << 16; SH->req = ++seq;
    dc_clean((uint32_t)(uintptr_t)&SH->req); drain();
    *(volatile uint16_t *)0x04000180 |= 0x2000;                                      // wakes the ARM7
    if (F.live) { wait(0); dc_inval((uint32_t)(uintptr_t)&SH->fin); settle(SH->fin); }
    F.live = 1; F.k = k; F.s = s; F.n = n; F.d = 0; F.c1 = c1;
}
// The same without waiting. A request that the ARM7 has not taken yet (it ends the one before first): N.
static struct { uint32_t on, k, s, n, c1; } N;
static uint32_t taken(void)
{
    if (!N.on) return 1;
    dc_inval((uint32_t)(uintptr_t)&SH->cur);
    if (SH->cur != seq) return 0;
    if (F.live) { dc_inval((uint32_t)(uintptr_t)&SH->fin); settle(SH->fin); }
    F.live = 1; F.k = N.k; F.s = N.s; F.n = N.n; F.d = 0; F.c1 = N.c1; N.on = 0;
    return 1;
}
static __attribute__((noinline)) uint32_t want(uint32_t rom)                         // 1: this page is there. 0: it is on its way
{
    uint32_t b = rom / CARD_BLK, x = rom % CARD_BLK / 512, k;
    if (b >= CARD_BLKS) b = CARD_BLKS - 1;
    if (!taken()) return 0;
    if (F.live) settle(progress());
    k = MAP[b];
    if (k && (W->have[k - 1][x >> 5] >> (x & 31) & 1)) return 1;
    if (F.live && k && F.k == k - 1 && x - F.s < F.n) {                                 // it comes with the command that runs now
        uint32_t t = F.c1;
        while (t <= F.d) t += PIECE;
        if (x - F.s < t) return 0;
    }
    if (!k) k = slot_for(b);
    N.c1 = rom / 512 == lastp + 1 ? 64 : 8; N.k = k - 1; N.s = x; N.n = gap(k - 1, x); N.on = 1;
    SH->sector = b * (CARD_BLK / 512) + x; SH->dst = CARD_SLOT(k - 1) + x * 512; SH->count = N.n | N.c1 << 8 | PIECE << 16; SH->req = ++seq;
    dc_clean((uint32_t)(uintptr_t)&SH->req); drain();
    *(volatile uint16_t *)0x04000180 |= 0x2000;
    return 0;
}
static __attribute__((noinline)) uint32_t fetch(uint32_t k, uint32_t b, uint32_t s, uint32_t follow)    // k: slot + 1 or 0; returns it when sector s is there
{
    if (N.on) { wait(0); taken(); k = MAP[b]; }
    if (F.live) {
        settle(progress());
        if (k && (W->have[k - 1][s >> 5] >> (s & 31) & 1)) return k;
        if (F.live && k && F.k == k - 1 && s - F.s < F.n) {                            // it comes with the command that runs now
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
    R32(0x0400411C) = 0; R32(0x04000064) = 0; R32(0x04000600) = 0x8000;                                   // capture off; no 3D command interrupt
    R16(0x04000180) = 0; R16(0x04000184) = 0xC408; R16(0x04000184) = 0;
    R32(0x04000214) = ~0u;
    SH->p0[1] = 3; dc_clean((uint32_t)(uintptr_t)&SH->p0[1]); drain();
    for (;;) { }
}
// The DS BIOS jumps to the address in 027FFD9Ch when the program on this CPU crashes (undefined instruction, access to a forbidden address). It has put its control register,
// the program status, r12 and the address below that word. The registers go into the note (card.h); the ARM7 writes it to the card and restarts the console.
#define VEC9 0x027FFD9Cu
static __attribute__((noinline)) void box_send(uint32_t mark)                            // the words above the stack pointer that are addresses in the game program; then the ARM7 may read
{
    const uint32_t *s = (const uint32_t *)(uintptr_t)(BOX->sp & ~3u); uint32_t n = 0;
    if ((BOX->sp >> 24) - 1 < 2) for (uint32_t i = 0; i < 160 && n < 24 && (uint32_t)(uintptr_t)(s + i) < 0x027FF000; i++) if (s[i] - 0x01FF8000 < 0x408000) BOX->stack[n++] = s[i];
    BOX->mark9 = mark;
    for (uint32_t a = (uint32_t)(uintptr_t)&BOX->mark9, e = a + 256; a < e; a += 32) dc_clean(a);
    drain();
}
static __attribute__((noinline)) void note9(void)                                        // T302: blank screens for 20 s: what the hardware and the program do (one time, in the picture interrupt)
{
    uint32_t c, x, y, a = R32(0x04000000), d = R32(0x04001000), m = R16(0x0400006C), n = R16(0x0400106C); volatile uint32_t *r = BOX->r;
    __asm__ volatile("mrs %0, cpsr\n orr %1, %0, #0x1F\n msr cpsr_c, %1\n mov %1, sp\n mov %2, lr\n msr cpsr_c, %0" : "=&r"(c), "=&r"(x), "=&r"(y));
    BOX->sp = x; BOX->lr = y;
    r[0] = (a >> 7 & 0x3F) | (a >> 16 & 3) << 6 | (d >> 7 & 0x3F) << 8 | (d >> 16 & 3) << 14 | ((m >> 14) << 5 | (m & 31)) << 16 | ((n >> 14) << 5 | (n & 31)) << 24;
    r[1] = R32(0x04000210); r[2] = R32(0x04000214) | R32(0x04000208) << 31; r[3] = R32(0x040001A4); r[4] = R16(0x040001A0) | (uint32_t)R16(0x04000204) << 16;
    r[5] = R16(0x040000BA) | (uint32_t)R16(0x040000C6) << 16; r[6] = R16(0x040000D2) | (uint32_t)R16(0x040000DE) << 16; r[7] = R16(0x04000184);
    box_send(BOX_WHITE);
}
__attribute__((used)) void crash9_c(void)
{
    for (uint32_t i = 0; i < 4; i++) BOX->bios[i] = R32(VEC9 - 16 + i * 4);
    box_send(BOX_MAGIC);
    for (;;) { dc_inval((uint32_t)(uintptr_t)&SH->shot); if (SH->shot == 3) clean9(); }
}
__attribute__((naked, used)) void crash9(void)
{
    __asm__("ldr r12, =0x02FB7A84\n stmia r12!, {r0-r11}\n msr cpsr_c, #0xDF\n str sp, [r12]\n str lr, [r12, #4]\n ldr sp, =0x02F9FFF0\n b crash9_c\n .ltorg");
}
// ---- direct card access (GitHub #11) ----
// Some games read the card with the card registers themselves, around the card library, and look how a real card answers (reads below 8000h). For that a game takes the bus
// (EXMEMCNT bit 11 = 0) with one small SDK function. That function calls lock(): MPU region 3 (GBA slot) then lies over 04000000h-041FFFFFh without access. The data abort of
// each access comes to trap9: the card registers are answered here, everything else is done as it is. It ends with the first page of the card library, with the bus
// given back, after many other accesses, or at an instruction that is not known here (then the access runs again without the block).
#define WIN 0x04000029u
static uint32_t old_r3, old_ap;
static struct { uint32_t ctl, left, at, kind, other, off; uint8_t cmd[8]; uint32_t irq, direct, miss, dma; } C;   // other: accesses that are not for the card (irq: in an interrupt); miss: how often the bus was held for long without a card access
static uint32_t cbuf[128] __attribute__((aligned(32)));
extern uint32_t fr9[17];
extern void trap9(void);
void page(uint32_t rom, uint32_t *dst);
static inline uint32_t rg3(void) { uint32_t v; __asm__ volatile("mrc p15, 0, %0, c6, c3, 0" : "=r"(v)); return v; }
static inline void rg3_set(uint32_t v) { __asm__ volatile("mcr p15, 0, %0, c6, c3, 0" :: "r"(v)); }
static inline uint32_t ap(void) { uint32_t v; __asm__ volatile("mrc p15, 0, %0, c5, c0, 2" : "=r"(v)); return v; }
static inline void ap_set(uint32_t v) { __asm__ volatile("mcr p15, 0, %0, c5, c0, 2" :: "r"(v)); }
static void win_end(void) { ap_set((ap() & ~0xF000u) | (old_ap & 0xF000u)); rg3_set(old_r3); }
#define WASTE 2000u
static uint32_t waste;                                                               // useless faults since the last direct read of data
uint32_t susp;                                                                       // 1: an interrupt has opened the block for its time
static inline void win_off(void) { susp = 0; if (rg3() == WIN) win_end(); }
// Interrupts in a hold run without the block: 13 us for each register access is more than an interrupt in each line has (Call of Duty 4). A running direct read keeps it (Pokemon Dash).
uint32_t irq_lr;                                                                     // where the BIOS goes on after the interrupt
__attribute__((used)) uint32_t irq_in(uint32_t lr) { if (susp) { irq_lr = lr; return 1; } if (C.direct || C.dma || C.left || waste < WASTE) return 0; win_end(); susp = 1; irq_lr = lr; return 1; }
__attribute__((used)) void irq_out(void) { if (susp) { susp = 0; if (R16(0x04000204) & 0x800) return; rg3_set(WIN); ap_set(old_ap & ~0xF000u); } }
static void vec9_set(void) { if (R32(VEC9) != (uint32_t)(uintptr_t)trap9) { R32(VEC9) = (uint32_t)(uintptr_t)trap9; dc_clean(VEC9); drain(); } }
__attribute__((used)) void lock(void)                                                // in place of the SDK function: "the bus to the ARM9"
{
    uint32_t c;
    win_off();
    R16(0x04000204) &= (uint16_t)~0x800;
    __asm__ volatile("mrc p15, 0, %0, c1, c0, 0" : "=r"(c));
    if (!(c & 1)) return;
    vec9_set();
    C.ctl = R32(0x040001A4) & 0x7F7FFFFFu; C.left = C.other = C.off = C.irq = C.direct = 0;
    old_r3 = rg3(); old_ap = ap(); rg3_set(WIN); ap_set(old_ap & ~0xF000u);
}
// ---- card reads by DMA (GitHub #15, #16) ----
// Some games need the end of a card read to come later, as the card interrupt: they start a read and only then note "loading". The page goes to the place of the DMA channel
// that waits for the card (start mode 5, from the data port); its destination register then says where the next page goes (the hardware has its own copy).
static uint32_t on_card(volatile uint32_t *d) { return (d[2] & 0xB8000000u) == 0xA8000000u && d[0] == 0x04100010; }
static uint32_t *cdma(void)                                                          // the registers of that DMA channel, or 0
{
    for (uint32_t a = 0x040000B0; a < 0x040000E0; a += 12) if (on_card((uint32_t *)(uintptr_t)a)) return (uint32_t *)(uintptr_t)a;
    return 0;
}
// The interrupt does not come from the card slot: a card can be in it, or it has no power. The delay comes from channel 0 of the DSi's new DMA (not open for DS games): two words with an interval between them, the time of a page on the fastest card; at its end interrupt 28.
#define ND_IRQ (1u << 28)
// Time in 33.5 MHz steps (measured on the console: one interval, none after the last word):
#define ND_FIRST 2600u                                                               // 78 us, a page on the fastest card: the game notes "loading" only after the start of a read
#define ND_NEXT 670u                                                                 // 20 us: the next pages start inside the card interrupt, so nothing can come too early
#define ND_LOOK 1000u                                                                // 30 us: the page is still on its way from the SD card
static uint32_t due, nd_to __attribute__((aligned(32)));
static void nd_arm(uint32_t t)
{
    R32(0x0400411C) = 0;
    R32(0x04004108) = (uint32_t)(uintptr_t)&nd_to; R32(0x0400410C) = 2; R32(0x04004110) = 2; R32(0x04004114) = t; R32(0x04004118) = 0;
    R32(0x0400411C) = 0xD0006800u;                                                   // on, interrupt, at once, blocks of one word, fill, fixed destination
    uint32_t c; __asm__ volatile("mrs %0, cpsr\n orr r12, %0, #0x80\n msr cpsr_c, r12" : "=r"(c) :: "r12");
    R32(0x04000210) |= ND_IRQ;
    __asm__ volatile("msr cpsr_c, %0" :: "r"(c));
}
static void hook9(void);
static uint32_t enter9;                                                              // where irq9 enters the game's dispatcher; 0: not the known one
static void card_irq(void)
{
    hook9();
    uint32_t m; __asm__ volatile("mrs %0, cpsr" : "=r"(m));
    if (enter9) { due = 1; nd_arm((m & 0x1F) == 0x12 ? ND_NEXT : ND_FIRST); return; }
    R16(0x040001A0) = (uint16_t)((R16(0x040001A0) & 3) | 0xC000);                    // an empty transfer in the card slot
    R32(0x040001A8) = 0x9F; R32(0x040001AC) = 0; R32(0x040001A4) = 0xA0000000u | 520;
}
static void to_dma(volatile uint32_t *d, uint32_t rom, uint32_t n)                   // n: a multiple of 512, as the address
{
    uint32_t a = d[1];
    for (; n; n -= 512, rom += 512, a += 512) page(rom, (uint32_t *)(uintptr_t)a);
    d[1] = a;
}
// A page that is not there yet: its order runs, and the delay starts again until it is there. Only then the game sees the interrupt.
static uint32_t pend_rom, *pend_d;
static void dma_page(uint32_t *d, uint32_t rom)
{
    hook9();
    if (!enter9 || want(rom)) to_dma(d, rom, 512); else { pend_d = d; pend_rom = rom; }
    card_irq();
}
__attribute__((used)) uint32_t pend9(void)                                           // interrupt 28. 0: nothing for the game; 1: another interrupt waits; else the place in the game's dispatcher
{
    uint32_t w = rg3() == WIN, r;
    if (w) rg3_set(0);
    R32(0x04000214) = ND_IRQ;
    if (due && pend_rom && want(pend_rom)) { uint32_t rom = pend_rom; pend_rom = 0; if (on_card(pend_d)) to_dma(pend_d, rom, 512); }     // (T364: the game can have stopped the read)
    if (due && !pend_rom && R32(0x04000210) & 0x80000) { due = 0; r = enter9; }
    else { if (due) nd_arm(ND_LOOK); r = (R32(0x04000210) & R32(0x04000214)) != 0; }       // the game holds the interrupt off: later
    if (w) rg3_set(WIN);
    return r;
}
// In place of the SDK function that sends the page command. The CPU read calls it too, with the destination.
__attribute__((used)) void cmd(uint32_t rom, uint32_t *dst)
{
    uint32_t *d = cdma();
    win_off();
    if (d) dma_page(d, rom); else page(rom, dst);
}
static void start(void)
{
    uint32_t s = C.ctl >> 24 & 7, a = (uint32_t)C.cmd[1] << 24 | (uint32_t)C.cmd[2] << 16 | (uint32_t)C.cmd[3] << 8 | C.cmd[4];
    C.ctl &= 0x7F7FFFFFu; C.left = !s ? 0 : s == 7 ? 4 : 0x100u << s; C.kind = C.cmd[0];
    C.direct = 1; C.miss = 0; C.irq = C.other = 0;
    if (C.kind == 0xB7) waste = 0;
    if (C.kind == 0xB7) { if (a < 0x8000) a = 0x8000 + (a & 0x1FF); C.at = a & ~3u; uint32_t *d = cdma(); if (d && C.left >= 512 && !(C.at & 0x1FF)) { uint32_t n = C.left; C.dma = 1; C.left = 0; if (n == 512) { dma_page(d, C.at); return; } to_dma(d, C.at, n); } else page(C.at & ~0x1FFu, cbuf); }
    if (!C.left && R16(0x040001A0) & 0x4000) card_irq();
}
static void oth(void)                                                                // a thread switch or an interrupt while a game holds the bus
{
    // Zoo Hospital holds the bus while it waits: 1,277 faults per picture with a limit of 400. A direct read starts right after the bus is taken (Bowser's Inside Story: no thread switch before it).
    if (C.dma && C.direct) return;                                                  // Pokemon Dash: a read by DMA goes on in interrupts, with the game's own work between the pages: up to its end
    if (!(C.direct || C.dma || C.left)) waste++;
    if ((fr9[16] & 0x1F) == 0x12 ? ++C.irq > 400 : ++C.other > (C.direct || C.dma || C.left ? 400u : C.miss < 8 && waste < WASTE ? 16u : 0u)) { C.off = 1; if (!C.direct && C.miss < 8) C.miss++; }
}
__attribute__((optimize("Os"), noinline)) static uint32_t rd(uint32_t a, uint32_t n)                                           // n: 1, 2, 4 bytes; a aligned
{
    if ((a & ~3u) == 0x04100010) {
        if (!C.left) return ~0u;
        C.left -= 4;
        if (C.kind == 0xB8) return SH->pad[0];
        if (C.kind != 0xB7) return ~0u;
        uint32_t v = cbuf[(C.at & 0x1FF) / 4];
        C.at += 4;
        if (C.left && !(C.at & 0x1FF)) page(C.at, cbuf);
        if (!C.left && R16(0x040001A0) & 0x4000) card_irq();
        return v;
    }
    if (a - 0x040001A4 < 4) return (C.ctl | (C.left ? 0x80800000u : 0)) >> (8 * (a & 3));
    if (a - 0x040001A8 < 8) return 0;                                                // write only (measured on the DSi)
    if (a - 0x040001A0 >= 4 && (a & ~1u) != 0x04000204 && a != 0x04004000) oth();
    return n == 4 ? R32(a) : n == 2 ? R16(a) : R8(a);
}
__attribute__((optimize("Os"), noinline)) static void wr(uint32_t a, uint32_t v, uint32_t n)
{
    if (a - 0x040001A4 < 12) {
        for (uint32_t i = 0; i < n; i++, a++, v >>= 8)
            if (a < 0x040001A8) { uint32_t k = 8 * (a & 3); C.ctl = (C.ctl & ~(0xFFu << k)) | (v & 0xFF) << k; if (a == 0x040001A7 && C.ctl >> 31) start(); }
            else C.cmd[a & 7] = (uint8_t)v;
        return;
    }
    if ((a & ~3u) == 0x04100010) return;
    if ((a & ~1u) == 0x04000204) { if (n > 1 ? v & 0x800 : (a & 1) && (v & 8)) { C.off = 1; if (C.miss) C.miss--; } }
    else if (a - 0x040001A0 >= 4) oth();
    if (n == 4) R32(a) = v; else if (n == 2) R16(a) = (uint16_t)v; else R8(a) = (uint8_t)v;
}
static uint32_t ror(uint32_t v, uint32_t n) { return n ? v >> n | v << (32 - n) : v; }
__attribute__((optimize("Os"), noinline)) static uint32_t ld(uint32_t a, uint32_t n) { uint32_t v = rd(a & ~(n - 1), n); return n == 4 ? ror(v, 8 * (a & 3)) : n == 2 ? v & 0xFFFF : v & 0xFF; }
// The instruction at fr9[15]; false: not one of these.
__attribute__((optimize("Os"))) static uint32_t step9(uint32_t *r)
{
    uint32_t pc = r[15], a, n, l, d, sx = 0;
    if (r[16] & 0x20) {
        uint32_t h = R16(pc), k = h >> 12, b = r[h >> 3 & 7], i = h >> 6 & 31;
        d = h & 7; l = h >> 11 & 1;
        if (k == 6) { a = b + i * 4; n = 4; }
        else if (k == 7) { a = b + i; n = 1; }
        else if (k == 8) { a = b + i * 2; n = 2; }
        else if (k == 5) { uint32_t q = h >> 9 & 7; a = b + r[h >> 6 & 7]; l = q >= 3; n = q == 0 || q == 4 ? 4 : q == 1 || q == 5 || q == 7 ? 2 : 1; sx = q == 3 || q == 7; }
        else if (k == 12) {
            uint32_t rb = h >> 8 & 7; a = r[rb];
            if (!(h & 0xFF)) return 0;
            for (uint32_t q = 0; q < 8; q++) if (h >> q & 1) { if (l) r[q] = ld(a, 4); else wr(a & ~3u, r[q], 4); a += 4; }
            if (!l || !(h >> rb & 1)) r[rb] = a;
            r[15] = pc + 2; return 1;
        } else return 0;
        if (l) { uint32_t v = ld(a, n); r[d] = sx ? (n == 1 ? (uint32_t)(int8_t)v : (uint32_t)(int16_t)v) : v; } else wr(a & ~(n - 1), r[d], n);
        r[15] = pc + 2; return 1;
    }
    uint32_t w = R32(pc), rn = w >> 16 & 15, up = w >> 23 & 1, pre = w >> 24 & 1, b = rn == 15 ? pc + 8 : r[rn], o;
    d = w >> 12 & 15; l = w >> 20 & 1;
    if ((w >> 25 & 7) == 4) {                                                        // load / store multiple
        uint32_t c = 0, m = w & 0xFFFF;
        if ((w >> 22 & 1) || !m || (m >> 15) || rn == 15) return 0;
        for (uint32_t q = 0; q < 15; q++) c += m >> q & 1;
        a = up ? b + (pre ? 4 : 0) : b - 4 * c + (pre ? 0 : 4);
        for (uint32_t q = 0; q < 15; q++) if (m >> q & 1) { if (l) r[q] = ld(a & ~3u, 4); else wr(a & ~3u, r[q], 4); a += 4; }
        if ((w >> 21 & 1) && !(l && (m >> rn & 1))) r[rn] = up ? b + 4 * c : b - 4 * c;
        r[15] = pc + 4; return 1;
    }
    if (d == 15) return 0;
    if ((w >> 26 & 3) == 1) {
        n = w >> 22 & 1 ? 1 : 4;
        if (w >> 25 & 1) {
            uint32_t v = r[w & 15], s = w >> 7 & 31, t = w >> 5 & 3;
            if ((w & 0x10) || (w & 15) == 15) return 0;
            o = t == 0 ? v << s : t == 1 ? (s ? v >> s : 0) : t == 2 ? (uint32_t)((int32_t)v >> (s ? s : 31)) : 0;
            if (t == 3) { if (!s) return 0; o = ror(v, s); }
        } else o = w & 0xFFF;
    } else if ((w >> 25 & 7) == 0 && (w & 0x90) == 0x90 && (w & 0x60)) {
        o = w >> 22 & 1 ? (w >> 4 & 0xF0) | (w & 15) : r[w & 15];
        uint32_t sh = w >> 5 & 3;
        if (!l && sh != 1) return 0;                                                 // two words
        n = sh == 2 ? 1 : 2; sx = sh >> 1;
    } else return 0;
    if (!up) o = -o;
    a = pre ? b + o : b;
    uint32_t v = 0;
    if (l) { v = ld(a, n); if (sx) v = n == 1 ? (uint32_t)(int8_t)v : (uint32_t)(int16_t)v; } else wr(a & ~(n - 1), r[d], n);
    if (!pre || (w >> 21 & 1)) r[rn] = b + o;
    if (l) r[d] = v;
    r[15] = pc + 4; return 1;
}
__attribute__((used)) uint32_t trap9_c(uint32_t *r)                                  // 1: the block goes on
{
    if (step9(r) && !C.off) return 1;
    win_end();
    return 0;
}
// Data abort: the BIOS has put {control register, status, r12, address + 8} below its vector and has switched the MPU off.
__asm__(".arm\n.balign 4\n.global trap9\ntrap9:\n mrc p15, 0, r12, c6, c3, 0\n sub r12, r12, #0x04000000\n cmp r12, #0x29\n bne crash9\n"
        " mrs r12, cpsr\n and r12, r12, #0x1F\n cmp r12, #0x17\n bne crash9\n"
        " mov r12, #0\n mcr p15, 0, r12, c6, c3, 0\n ldr r12, 8f\n ldr r12, [r12]\n mcr p15, 0, r12, c1, c0, 0\n"
        " ldr r12, 9f\n stmia r12, {r0-r11}\n ldr r4, 8f\n ldmia r4, {r0-r3}\n str r2, [r12, #48]\n str r1, [r12, #64]\n sub r3, r3, #8\n str r3, [r12, #60]\n"
        " and r5, r1, #0x1F\n cmp r5, #0x10\n moveq r5, #0x1F\n orr r5, r5, #0xC0\n mrs r6, cpsr\n mov r7, sp\n"
        " msr cpsr_c, r5\n str sp, [r12, #52]\n str lr, [r12, #56]\n msr cpsr_c, r6\n"
        " ldr sp, 7f\n mov r0, r12\n bl trap9_c\n add sp, r7, #16\n ldr r12, 9f\n ldr r1, [r12, #64]\n msr spsr_cxsf, r1\n"
        " msr cpsr_c, r5\n ldr sp, [r12, #52]\n ldr lr, [r12, #56]\n msr cpsr_c, r6\n ldr lr, [r12, #60]\n"
        " cmp r0, #0\n movne r1, #0x04000000\n orrne r1, r1, #0x29\n mcrne p15, 0, r1, c6, c3, 0\n ldmia r12, {r0-r12}\n movs pc, lr\n"
        "7: .word 0x02F9FFF0\n8: .word 0x027FFD8C\n9: .word fr9\n");
uint32_t fr9[17] __attribute__((aligned(32)));
static inline uint32_t empty(uint32_t e) { uint32_t c = R32(e), b = R16(e + 0x6C); return !(c >> 16 & 3) || c & 0x80 || !(c & 0x1F00) || ((b >> 14) - 1 < 2 && (b & 31) >= 16); }
__attribute__((used)) void irq9_c(const uint32_t *bios)                                 // the BIOS's stack frame: r0-r3, r12, lr
{
    dc_inval((uint32_t)(uintptr_t)&SH->shot);
    if (SH->shot == 3) clean9();
    vec9_set();
    SH->p0[2] = bios[5];
    static uint32_t l7;                                                              // once per picture: the VBlank can wait in IF while other interrupts (the card's) are served first
    if (SH->vbl7 == l7) return;
    l7 = SH->vbl7;
    if (due) R32(0x04000210) |= ND_IRQ;                                              // a game can write the whole mask
    static uint32_t blank;                                                           // both screens off, white, black or without any layer
    if (!empty(0x04000000) || !empty(0x04001000)) blank = 0;
    else if (++blank == (SH->test == 906 ? 500u : 1200u) && !BOX->mark9) note9();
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
// Bit 20 of IF = "card pulled out": a game that listens to it stops for ever; the slot has nothing to do with this game (eng7.c does the same on its side).
__asm__(".arm\nout9: bl irq_out\n ldr r1, 6f\n ldr pc, [r1]\n6: .word irq_lr\n7: .word out9\n8: mov r0, lr\n push {r4, lr}\n bl irq_in\n pop {r4, lr}\n cmp r0, #0\n ldrne lr, 7b\n b 5f\n"
        "irq9: mrc p15, 0, r0, c6, c3, 0\n ldr r1, 9f\n sub r0, r0, #0x04000000\n ldr r1, [r1]\n cmp r0, #0x29\n cmpne r1, #1\n beq 8b\n5: mov r1, #0x04000000\n ldr r0, [r1, #0x214]\n tst r0, #0x10000000\n tsteq r0, #0x100000\n bne 3f\n4: tst r0, #1\n beq 2f\n push {r4, lr}\n add r0, sp, #8\n bl irq9_c\n pop {r4, lr}\n2: ldr r0, 1f\n ldr pc, [r0]\n3: tst r0, #0x100000\n beq 10f\n mov r0, #0x100000\n str r0, [r1, #0x214]\n ldr r0, [r1, #0x214]\n ldr r2, [r1, #0x210]\n tst r2, r0\n bxeq lr\n tst r0, #0x10000000\n beq 4b\n10: push {r4, lr}\n bl pend9\n pop {r4, lr}\n cmp r0, #1\n bxlo lr\n mov r1, #0x04000000\n ldreq r0, [r1, #0x214]\n beq 4b\n mov r2, r0\n add r12, r1, #0x210\n mov r1, #0x80000\n push {lr}\n bx r2\n1: .word old9\n9: .word susp\n");
static void hook9(void)
{
    uint32_t v;
    __asm__ volatile("mrc p15, 0, %0, c9, c1, 0" : "=r"(v));
    v = (v & ~0xFFFu) + 0x3FFC;
    if (R32(v) == (uint32_t)(uintptr_t)irq9) return;
    due = 0; pend_rom = 0; R32(0x0400411C) = 0;                                      // a new start of the game (also its own soft reset): no old page
    old9 = R32(v); dc_clean((uint32_t)(uintptr_t)&old9); drain();
    // The dispatcher: push {lr}; r12 = 04000210h; IE and IF; then "mov r3, #80000000h; clz ..." with the open interrupts in r1.
    enter9 = 0;
    for (uint32_t a = old9; a < old9 + 80 && !(old9 & 3); a += 4) if (R32(a) == 0xE3A03102 && R32(old9) == 0xE92D4000) { enter9 = a; break; }
    if (!enter9) SH->p0[1] = 0xD15;                                                  // for the test record
    R32(v) = (uint32_t)(uintptr_t)irq9;
}
__attribute__((section(".text.0"), naked, used)) void entry(void) { __asm__("b page\n b raw\n b dma\n b lock\n b cmd"); }   // +0, +4, +8, +12, +16
__attribute__((used)) void page(uint32_t rom, uint32_t *dst)
{
    win_off();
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
    win_off();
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
