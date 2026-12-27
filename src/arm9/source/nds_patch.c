// OpenDSi: DS card games from the SD card: finds and replaces the card functions of a game. Clean-room code: made from GBATEK
// (card registers, command B7h / B8h) and from an analysis of the games' own code; no code from other loaders.
// The functions are found by what they do (registers and command bytes in their code), never by the title.
#include "nds_patch.h"
#include <string.h>
#define A9W(o) (*(uint32_t *)(void *)(b + (o)))
#define NOFN 0xFFFFFFFFu
#define FN_MAX 0x600u

static uint32_t armimm(uint32_t w) { uint32_t r = (w >> 7) & 30, v = w & 0xFF; return r ? v >> r | v << (32 - r) : v; }
static bool is_imm(uint32_t w) { return ((w >> 25) & 7) == 1; }
static bool is_push(uint32_t w) { return (w & 0xFFFF4000u) == 0xE92D4000u || w == 0xE52DE004u; }
// First push at or above o.
static uint32_t fn_start(const uint8_t *b, uint32_t o)
{
    for (uint32_t k = 0; k < FN_MAX && o >= k; k += 4) if (is_push(A9W(o - k))) return o - k;
    return NOFN;
}
// End of the code: the first pool word that one of its pc loads uses.
static uint32_t fn_end(const uint8_t *b, uint32_t len, uint32_t s)
{
    uint32_t e = NOFN;
    for (uint32_t o = s; o < e && o + 4 <= len && o - s < FN_MAX; o += 4) {
        uint32_t w = A9W(o);
        if ((w & 0x0FFF0000u) == 0x059F0000u && o + 8 + (w & 0xFFF) < e) e = o + 8 + (w & 0xFFF);
    }
    return e == NOFN ? s : e;
}
enum { P_B7 = 1, P_B8 = 2, P_RDY = 4, P_BUSY = 8, P_A1 = 16, P_RAW = 32 };
static uint32_t fn_props(const uint8_t *b, uint32_t s, uint32_t e)
{
    uint32_t p = 0;
    for (uint32_t o = s; o < e; o += 4) {
        uint32_t w = A9W(o), v = armimm(w), op = (w >> 21) & 15;
        if (!is_imm(w)) continue;
        if ((w & 0xFFFF0FFFu) == 0xE3A000B7u) p |= P_RAW;                    // mov rX, #B7h: a command made byte by byte
        if ((w & 0xFFFF0FFFu) == 0xE3A000B8u) p |= P_B8;                     // SDK 5: the number of the command, for a helper
        if (v == 0xB7000000u) p |= P_B7;
        if (v == 0xB8000000u) p |= P_B8;
        if (v == 0xA1000000u) p |= P_A1;
        if ((op == 0 || op == 8) && v == 0x00800000u) p |= P_RDY;
        if ((op == 0 || op == 8) && v == 0x80000000u) p |= P_BUSY;
    }
    return p;
}
static uint32_t arm_b(uint32_t from, uint32_t to, bool link) { return (link ? 0xEB000000u : 0xEA000000u) | (((to - from - 8) >> 2) & 0xFFFFFFu); }
static uint32_t b_target(uint32_t o, uint32_t w) { return o + 8 + (uint32_t)((int32_t)(w << 8) >> 6); }

// The page loop of the CPU read function: "lsr r0, rP, #8" (command) .. the branch that waits for the end of the transfer.
static bool patch_pio(uint8_t *b, uint32_t s, uint32_t e, uint32_t eng, const ndspatch_t *p)   // eng NOFN: the page call goes into the rest of the loop
{
    uint32_t i0 = NOFN, i1 = NOFN, rp = 0, rd = 16; bool busy = false;
    for (uint32_t o = s; o < e; o += 4) {
        uint32_t w = A9W(o);
        if (i0 == NOFN) { if ((w & 0xFFFFFFF0u) == 0xE1A00420u) { i0 = o; rp = w & 15; } continue; }
        if ((w & 0x0FF00FF0u) == 0x07800100u) rd = (w >> 16) & 15;            // str rX, [rD, rI, lsl #2]
        uint32_t op = (w >> 21) & 15;
        if (is_imm(w) && (op == 0 || op == 8) && armimm(w) == 0x80000000u) busy = true;
        else if (busy && (w & 0x0F000000u) == 0x0A000000u && b_target(o, w) > i0 && b_target(o, w) < o) { i1 = o + 4; break; }
    }
    if (i0 == NOFN || i1 == NOFN || rd > 15 || i1 - i0 < 16) return false;
    if (eng == NOFN) {
        eng = i0 + 16;
        if (eng + p->eng9_words * 4 > i1) return false;
        memcpy(b + eng, p->eng9, p->eng9_words * 4);
    }
    A9W(i0) = 0xE1A00000u | rp;                                              // mov r0, rP
    A9W(i0 + 4) = 0xE1A01000u | rd;                                          // mov r1, rD
    A9W(i0 + 8) = arm_b(i0 + 8, eng, true);
    A9W(i0 + 12) = arm_b(i0 + 12, i1, false);
    return true;
}
static void patch_const(uint8_t *b, uint32_t s, uint32_t v)                  // the function returns v
{
    A9W(s) = 0xE59F0000u; A9W(s + 4) = 0xE12FFF1Eu; A9W(s + 8) = v;
}
// Calls f for each ARM function of b that loads the literal v.
typedef void (*fnfun_t)(ndspatch_t *p, uint8_t *b, uint32_t len, uint32_t s, uint32_t e, uint32_t *out);
// One pass finds all places in the ARM9 program. Six words or half words are looked for at once; everything else about a place is checked afterwards.
#ifdef __arm__
#define COLD_ARM __attribute__((section(".twl.text"), noinline, target("arm"), optimize("O2")))
#define COLD_DATA __attribute__((section(".twl.rodata")))
#else
#define COLD_ARM
#define COLD_DATA
#endif
#define POOLS 128
static uint32_t pool_at[POOLS], pool_n; static const uint8_t *pool_b;               // the words 04100010h of the program at pool_b, in order (pool_n > POOLS: too many, search again)
static uint32_t lock_at;
static const uint32_t K9[6] COLD_DATA = { 0x04100010u, 0x0200002Bu, 0xE3A0202Au, 0xE3C00B02u, 0x222Au, 0x222A0000u }, K7[6] COLD_DATA = { 0x04100010u, 0x04100010u, 0x04100010u, 0x04100010u, 0xFFFFFFFFu, 0xFFFFFFFFu };
COLD_ARM static const uint32_t *hit(const uint32_t *q, const uint32_t *e, const uint32_t *k)      // the next word that is k[0..3], has k[4] above or k[5] below; e: none
{
#ifdef __arm__
    uint32_t x;
    __asm__ volatile("ldmia %[k], {r4-r9}\n cmp %[q], %[e]\n bhs 2f\n"
        "1: ldr %[x], [%[q]], #4\n cmp r8, %[x], lsr #16\n cmpne %[x], r4\n cmpne %[x], r5\n cmpne %[x], r6\n cmpne %[x], r7\n cmpne r9, %[x], lsl #16\n beq 3f\n cmp %[q], %[e]\n blo 1b\n"
        "2: mov %[q], %[e]\n b 4f\n3: sub %[q], %[q], #4\n4:\n"
        : [q] "+r"(q), [x] "=&r"(x) : [e] "r"(e), [k] "r"(k) : "r4", "r5", "r6", "r7", "r8", "r9", "cc", "memory");
    return q;
#else
    for (; q < e; q++) if (*q == k[0] || *q == k[1] || *q == k[2] || *q == k[3] || *q >> 16 == k[4] || *q << 16 == k[5]) return q;
    return e;
#endif
}
static __attribute__((section(".twl.text"), noinline)) uint32_t next_pool(const uint8_t *b, uint32_t len, uint32_t l)      // the next word 04100010h from l on; NOFN: none
{
    if (b == pool_b && pool_n <= POOLS) {
        for (uint32_t i = 0; i < pool_n; i++) if (pool_at[i] >= l && A9W(pool_at[i]) == 0x04100010u) return pool_at[i];
        return NOFN;
    }
    const uint32_t *e = (const uint32_t *)(const void *)(b + (len & ~3u)), *q = hit((const uint32_t *)(const void *)(b + l), e, K7);
    return q < e ? (uint32_t)((const uint8_t *)q - b) : NOFN;
}
static void each_fn(ndspatch_t *p, uint8_t *b, uint32_t len, uint32_t v, fnfun_t f, uint32_t *out)
{
    (void)v;
    for (uint32_t l = 0; (l = next_pool(b, len, l)) != NOFN; l += 4) {
        uint32_t last = NOFN;
        for (uint32_t o = l > 0xFFC ? l - 0xFFC : 0; o < l; o += 4) {
            uint32_t w = A9W(o);
            if ((w & 0x0FFF0000u) != 0x059F0000u || o + 8 + (w & 0xFFF) != l) continue;
            uint32_t s = fn_start(b, o);
            if (s == NOFN || s == last) continue;
            last = s;
            f(p, b, len, s, fn_end(b, len, s), out);
        }
    }
}
static bool sdk5(ndspatch_t *p, uint8_t *b, uint32_t len, uint32_t s, uint32_t e, bool th);
static void sort9(ndspatch_t *p, uint8_t *b, uint32_t len, uint32_t s, uint32_t e, uint32_t *out)
{
    uint32_t k = fn_props(b, s, e);
    if ((k & (P_B7 | P_RDY | P_BUSY)) == (P_B7 | P_RDY | P_BUSY)) out[0] = s;        // the CPU read
    else if ((k & (P_B7 | P_RAW | P_B8 | P_RDY | P_BUSY)) == (P_RDY | P_BUSY)) { if (!(p->found & NP_PIO)) sdk5(p, b, len, s, e, false); }
    else if ((k & (P_RAW | P_RDY | P_BUSY)) == (P_RAW | P_RDY | P_BUSY)) {           // the direct reader
        if (e - s >= p->raw9_words * 4) { memcpy(b + s, p->raw9, p->raw9_words * 4); p->found |= NP_RAW; }
    } else if ((k & (P_B7 | P_RDY)) == P_B7) out[1] = s;                               // starts a DMA page
    else if ((k & (P_B8 | P_RDY)) == (P_B8 | P_RDY)) { patch_const(b, s, p->chip_id); p->found |= NP_ID9; }
}
static void sort7(ndspatch_t *p, uint8_t *b, uint32_t len, uint32_t s, uint32_t e, uint32_t *out)
{
    (void)len; (void)out;
    if ((fn_props(b, s, e) & (P_B8 | P_RDY)) == (P_B8 | P_RDY)) { patch_const(b, s, p->chip_id); p->found |= NP_ID7; }
}
// The three byte functions of the save chip (each: one SPI transfer at 040001A2h, one byte of the SDK's record {left, source, destination, equal}).
static uint32_t spi7(ndspatch_t *p, uint8_t *b, uint32_t len)
{
    uint32_t done = 0;
    for (uint32_t l = 0; l + 4 <= len; l += 4) {
        if (A9W(l) != 0x040001A2u) continue;
        uint32_t s = NOFN, off = 0, kind = 1; bool rec = false, strb = false, cmp = false;
        for (uint32_t o = l > 0x80 ? l - 0x80 : 0; o < l; o += 4)           // first load of this literal, then up to the end of the function before
            if ((A9W(o) & 0x0FFF0000u) == 0x059F0000u && o + 8 + (A9W(o) & 0xFFF) == l) { s = o; break; }
        if (s == NOFN) continue;
        for (uint32_t k = 0; k < 0x40 && s >= 4; k += 4) {                  // code words only: a pool word or the return before ends it
            uint32_t w = A9W(s - 4);
            if (w == 0xE12FFF1Eu || (w >> 28) != 0xE || (w >> 16) == 0x0400u) break;
            s -= 4;
        }
        for (uint32_t o = s; o < l; o += 4) {
            uint32_t w = A9W(o);
            if (!rec && (w & 0x0FFF0000u) == 0x05900000u && (w & 0xFFF) < 0x20) { rec = true; off = w & 0xFFF; }   // ldr rX, [r0, #n]
            if ((w & 0x0FF00000u) == 0x05C00000u) strb = true;
            if ((w & 0x0FF0FFF0u) == 0x01500000u) cmp = true;                                                       // cmp rA, rB
        }
        kind = strb ? 0 : cmp ? 2 : 1;
        uint32_t back = kind == 0 ? 8 : 4;
        if (!rec || off < back || l - s < 0x30) continue;
        A9W(s) = 0xE59F1000u; A9W(s + 4) = 0xE59FF000u; A9W(s + 8) = kind | (off - back) << 4; A9W(s + 12) = p->eng7 + 4;
        done |= 1u << kind;
    }
    return done;
}
#define T16(o) (*(uint16_t *)(void *)(b + (o)))
// ---- SDK 5 (the time of the DSi; Pokemon Black): a helper makes the page command ("mov rX, #B7h"); one function says if a read can use DMA ----
// ARM: Pokemon Black. Thumb: Pokemon Black 2.
#ifdef __arm__
#define LATE __attribute__((section(".text_sdk5"), noinline))                       // rare code: no hot code moves (odsi_arm9.ld)
#else
#define LATE
#endif
static __attribute__((section(".twl.text"), noinline)) void lock_fn(ndspatch_t *p, uint8_t *b, uint32_t len);
static LATE uint32_t bl_to(const uint8_t *b, uint32_t len, uint32_t o, bool th)      // target of the call at o
{
    uint32_t t;
    if (!th) { if ((A9W(o) >> 24) != 0xEB) return NOFN; t = b_target(o, A9W(o)); }
    else {
        uint32_t w = T16(o), x = T16(o + 2), d = (w & 0x7FF) << 12 | (x & 0x7FF) << 1;
        if ((w >> 11) != 30 || (x >> 11) != 31) return NOFN;
        t = o + 4 + (d & 0x400000u ? d | 0xFF800000u : d);
    }
    return t < len - 0x40 ? t : NOFN;
}
static LATE bool page_cmd(const uint8_t *b, uint32_t t, bool th)                     // the helper: B7h in its first instructions
{
    for (uint32_t o = t; o < t + 0x10; o += th ? 2 : 4) if (th ? (T16(o) & 0xF8FFu) == 0x20B7u : (A9W(o) & 0xFFFF0FFFu) == 0xE3A000B7u) return true;
    return false;
}
// T280: ARM code: the helper is always the same 13 words. The engine takes its place: the game keeps its DMA reads, and their end is the card interrupt (GitHub #15).
static __attribute__((section(".twl.text"), noinline)) bool sdk5_irq(ndspatch_t *p, uint8_t *b, uint32_t len, uint32_t s, uint32_t g, uint32_t i0, uint32_t i1, uint32_t rd)
{
    if (g + 52 > len || p->eng9_words != 10 || A9W(g) != 0xE92D4008u || A9W(g + 4) != 0xE1A01000u || A9W(g + 8) != 0xE3A000B7u || A9W(g + 40) != 0xE8BD8008u || A9W(g + 48) != 0x040001A4u) return false;
    memcpy(b + g, p->eng9, 40);
    for (uint32_t o = g; o < g + 40; o += 4) if (A9W(o) == p->eng9_ram) A9W(o) = p->eng9_ram + 16;
    A9W(i0 + 4) = 0xE1A01000u | rd; A9W(i0 + 8) = arm_b(i0 + 8, g, true); A9W(i0 + 12) = arm_b(i0 + 12, i1, false);
    p->pio_at = p->a9_ram + s; p->dma_at = p->a9_ram + g; p->found |= NP_PIO | NP_DMA | NP_CIRQ;
    return true;
}
#ifndef __APPLE__
// Keeps the addresses of all that follows in main RAM (the speed of the GBA side depends on them): the place that sdk5() had until 0.5.6.
__attribute__((naked, used, section(".text_sdk5"))) static void late_fill(void) { __asm__(".space 1032"); }
#endif
static __attribute__((section(".twl.text"), noinline)) bool sdk5(ndspatch_t *p, uint8_t *b, uint32_t len, uint32_t s, uint32_t e, bool th)        // s..e: a function that reads the data port
{
    uint32_t z = th ? 2 : 4, c = NOFN, g = 0, rd = 16, i1 = NOFN;
    for (uint32_t o = s + z; o < e; o += z) {
        uint32_t w = th ? T16(o) : A9W(o), to = NOFN, t;
        if (c == NOFN) { t = bl_to(b, len, o, th); if (t != NOFN && page_cmd(b, t, th)) { c = o; g = t; } continue; }
        if (th) {
            if ((w & 0xFE00u) == 0x5000u) rd = (w >> 3) & 7;                     // str rX, [rD, rI]
            if ((w & 0xFF00u) == 0xD100u) to = o + 4 + (uint32_t)(int32_t)(int8_t)(w & 0xFF) * 2;
        } else {
            if ((w & 0x0FF00FF0u) == 0x07800100u) rd = (w >> 16) & 15;           // str rX, [rD, rI, lsl #2]
            if ((w >> 24) == 0x1A) to = b_target(o, w);
        }
        if (rd < 16 && to > c && to < o) { i1 = o + z; break; }                  // bne: the transfer is not at its end
    }
    uint32_t i0 = th ? c : c - 4;                                                // ARM: mov r0, rP before the call
    if (c == NOFN || i1 == NOFN || i1 - i0 < 16 || (!th && (A9W(i0) & 0xFFFFFFF0u) != 0xE1A00000u)) return false;
    if (!th && sdk5_irq(p, b, len, s, g, i0, i1, rd)) return true;
    // The start of a DMA read calls the helper too. Its caller asks before: "bl can_dma; cmp r0, #0; beq (behind the start)".
    uint32_t lo = s > 0x1000 ? s - 0x1000 : 0, hi = s + 0x1000 < len ? s + 0x1000 : len - 4, f = NOFN;
    for (uint32_t o = lo; o < hi && f == NOFN; o += z) {
        if ((o >= s && o < e) || bl_to(b, len, o, th) != g) continue;
        uint32_t d = th ? NOFN : fn_start(b, o);
        if (th) for (uint32_t k = 0; k < 0x200 && o >= k; k += 2) if ((T16(o - k) & 0xFF00u) == 0xB500u) { d = o - k; break; }
        if (d == NOFN) continue;
        for (uint32_t q = lo; q < hi && f == NOFN; q += z) {
            if (bl_to(b, len, q, th) != d) continue;
            for (uint32_t k = q - 12; k + 0x100 > q && k > lo; k -= z) {
                uint32_t t = bl_to(b, len, k, th), x;
                if (t == NOFN) continue;
                if (th) { if (T16(k + 4) != 0x2800 || (T16(k + 6) & 0xFF00u) != 0xD000u) continue; x = k + 10 + (uint32_t)(int32_t)(int8_t)(T16(k + 6) & 0xFF) * 2; }
                else { if (A9W(k + 4) != 0xE3500000u || (A9W(k + 8) >> 24) != 0x0A) continue; x = b_target(k + 8, A9W(k + 8)); }
                if (x > q && x < q + 0x200) { f = t; break; }
            }
        }
    }
    if (f == NOFN) return false;
    uint32_t room = 0, eng = (f + 8 + 3) & ~3u, need = eng - f + p->eng9_words * 4; bool al = false;
    for (uint32_t o = f; o < f + 0x100; o += z) {                                // up to its return; it looks at the alignment to 32 bytes
        uint32_t w = th ? T16(o) : A9W(o);
        if (th ? (w & 0xF8FFu) == 0x201Fu : (w & 0xFFF0F0FFu) == 0xE310001Fu) al = true;
        if (o > f && (th ? (w & 0xFF00u) == 0xBD00u : (w & 0xFFFF8000u) == 0xE8BD8000u)) { room = o + z - f; break; }
    }
    if (!al || room < need) return false;
    if (th) {
        T16(f) = 0x2000; T16(f + 2) = 0x4770;                                    // "no DMA": the CPU read does it, in the card thread
        T16(i0) = (uint16_t)(0x1C01u | rd << 3);                                 // mov r1, rD (r0: the page, set for the helper)
        uint32_t d = eng - ((i0 + 2 + 4) & ~3u);
        T16(i0 + 2) = (uint16_t)(0xF000u | ((d >> 12) & 0x7FF)); T16(i0 + 4) = (uint16_t)(0xE800u | ((d >> 1) & 0x7FE));
        T16(i0 + 6) = (uint16_t)(0xE000u | (((i1 - (i0 + 6) - 4) >> 1) & 0x7FF));
    } else {
        A9W(f) = 0xE3A00000u; A9W(f + 4) = 0xE12FFF1Eu;
        A9W(i0 + 4) = 0xE1A01000u | rd;
        A9W(i0 + 8) = arm_b(i0 + 8, eng, true);
        A9W(i0 + 12) = arm_b(i0 + 12, i1, false);
    }
    memcpy(b + eng, p->eng9, p->eng9_words * 4);
    p->pio_at = p->a9_ram + s; p->dma_at = p->a9_ram + f; p->found |= NP_PIO | NP_DMA;
    return true;
}
// ---- the same functions in games whose SDK is Thumb code ----
static bool t_isb(uint32_t w, uint32_t o, uint32_t *to)                      // conditional branch
{
    if ((w & 0xF000u) != 0xD000u || (w & 0x0F00u) >= 0x0E00u) return false;
    *to = o + 4 + (uint32_t)(int32_t)(int8_t)(w & 0xFF) * 2;
    return true;
}
static uint32_t t_blx(uint8_t *b, uint32_t o, uint32_t to)                   // blx to ARM code at to (word aligned)
{
    uint32_t d = to - ((o + 4) & ~3u);
    T16(o) = (uint16_t)(0xF000u | ((d >> 12) & 0x7FF)); T16(o + 2) = (uint16_t)(0xE800u | ((d >> 1) & 0x7FE));
    return o + 4;
}
static bool t_pio(uint8_t *b, uint32_t s, uint32_t l, const ndspatch_t *p)
{
    uint32_t i0 = NOFN, i1 = NOFN, rd = 16;
    for (uint32_t o = s; o < l; o += 2) {
        uint32_t w = T16(o), to;
        if (i0 == NOFN) { if ((w & 0xFFF8u) == 0x0A08u) i0 = o; continue; }  // lsr rX, r1, #8
        if ((w & 0xFE00u) == 0x5000u) rd = (w >> 3) & 7;                     // str rX, [rD, rI]
        if (rd < 8 && t_isb(w, o, &to) && to > i0 && to < o && (w & 0x0F00u) == 0x0100u) { i1 = o + 2; break; }
    }
    if (i0 == NOFN || i1 == NOFN) return false;
    uint32_t e = (i0 + 10 + 3) & ~3u;                                        // the page call goes into the rest of the loop
    if (e + p->eng9_words * 4 > i1 || rd == 0) return false;
    T16(i0) = 0x1C08; T16(i0 + 2) = (uint16_t)(0x1C01u | rd << 3);           // mov r0, r1; mov r1, rD
    t_blx(b, i0 + 4, e);
    T16(i0 + 8) = (uint16_t)(0xE000u | (((i1 - (i0 + 8) - 4) >> 1) & 0x7FF));
    memcpy(b + e, p->eng9, p->eng9_words * 4);
    return true;
}
static void t_const(uint8_t *b, uint32_t s, uint32_t v)
{
    uint32_t k = s & 2;
    T16(s) = (uint16_t)(0x4800u | k >> 1); T16(s + 2) = 0x4770; T16(s + 4 + k) = (uint16_t)v; T16(s + 6 + k) = (uint16_t)(v >> 16);
}
static void end_stub(uint8_t *b, uint32_t ctx, uint32_t off, const ndspatch_t *p)         // 40 bytes of ARM code: calls the engine's dma() and returns its 0
{
    static const uint32_t c[6] = { 0xE59F2010u, 0xEE062F11u, 0xE59F000Cu, 0xE59F100Cu, 0xE59F200Cu, 0xE12FFF12u };   // ldr r2; mcr p15, 0, r2, c6, c1, 0; ldr r0, r1, r2; bx r2
    memcpy(b, c, sizeof c);
    A9W(24) = 0x0200002Fu; A9W(28) = ctx; A9W(32) = off; A9W(36) = p->eng9_ram + 8;
}
// The card library's record of a read (its address: the first word that the DMA function loads): {ROM address, destination, length, DMA number} .. {end function, its argument}.
// Returns offset of the destination | that of the end function << 8 | alignment that the DMA needs << 16; 0: not clear.
static uint32_t end_fields(uint8_t *b, uint32_t len, uint32_t dma, uint32_t de, uint32_t pio, uint32_t *ctx)
{
    uint32_t rc = 16, rx = 16, d = 0, al = 0, cb = 0;
    for (uint32_t o = dma; o < de; o += 4) {                                 // ldr rC, [pc, #n]; the first ldr rX, [rC, #d] is the destination; ands rY, rX, #3 or #31
        uint32_t w = A9W(o);
        if (rc == 16) { if ((w & 0x0FFF0000u) == 0x059F0000u) { rc = (w >> 12) & 15; *ctx = A9W(o + 8 + (w & 0xFFF)); } continue; }
        if (rx == 16) { if ((w & 0x0FFF0000u) == (0x05900000u | rc << 16)) { d = w & 0xFFF; rx = (w >> 12) & 15; } continue; }
        if ((w & 0x0FFF0F00u) == (0x02100000u | rx << 16)) { al = w & 0xFF; break; }
    }
    if ((al != 3 && al != 31) || d < 4 || d > 64 || (d & 3) || (*ctx >> 24) != 2) return 0;
    for (uint32_t o = pio > 0x800 ? pio - 0x800 : 40; o + 4 <= len && o < pio + 0x600; o += 4) {      // mov r0, rB; blx rA, with rA and rB from two neighbour words of a record
        uint32_t w = A9W(o), m = A9W(o - 4), a = w & 15, x = m & 15, la = 0, lb = 0;
        if ((w & 0xFFFFFFF0u) != 0xE12FFF30u || (m & 0xFFFFFFF0u) != 0xE1A00000u) continue;
        for (uint32_t k = o - 8; k + 160 > o && k; k -= 4) {
            uint32_t v = A9W(k), r = (v >> 12) & 15;
            if ((v & 0x0FF00000u) != 0x05900000u) continue;
            if (r == a && !la) la = v & 0xF0FFFu;
            if (r == x && !lb) lb = v & 0xF0FFFu;
        }
        if (!la || lb != la + 4) continue;
        la &= 0xFFF;
        if (cb && cb != la) return 0;
        cb = la;
    }
    return cb > d + 8 && cb < 128 ? d | cb << 8 | al << 16 : 0;
}
static uint32_t t_end_fields(uint8_t *b, uint32_t len, uint32_t dma, uint32_t pio, uint32_t *ctx)      // the same for Thumb code
{
    uint32_t rc = 8, d = 0, al = 0, cb = 0;
    for (uint32_t o = dma; o < dma + 0x30; o += 2) {
        uint32_t w = T16(o);
        if (rc == 8) { if ((w >> 11) == 9) { uint32_t l = ((o + 4) & ~3u) + (w & 0xFF) * 4; if (l + 4 > len || l < dma + 48) return 0; rc = (w >> 8) & 7; *ctx = A9W(l); } continue; }
        if (!d) { if ((w & 0xF838u) == (0x6800u | rc << 3)) d = (w >> 6 & 31) * 4; continue; }
        if ((w & 0xF8FFu) == 0x2003u || (w & 0xF8FFu) == 0x201Fu) { al = w & 0xFF; break; }              // mov rY, #3 or #31
    }
    if (!al || d < 4 || d > 64 || (*ctx >> 24) != 2) return 0;
    for (uint32_t o = pio > 0x800 ? pio - 0x800 : 40; o + 4 <= len && o < pio + 0x600; o += 2) {
        uint32_t w = T16(o), m = T16(o - 2), a = w >> 3 & 7, x = m >> 3 & 7, la = 0, lb = 0;
        if ((w & 0xFFC7u) != 0x4780u || ((m & 0xFFC7u) != 0x1C00u && (m & 0xFFC7u) != 0x4600u)) continue;             // mov r0, rB; blx rA
        for (uint32_t k = o - 4; k + 100 > o && k; k -= 2) {
            uint32_t v = T16(k), r = v & 7;
            if ((v & 0xF800u) != 0x6800u) continue;
            if (r == a && !la) la = v & 0x7F8u;
            if (r == x && !lb) lb = v & 0x7F8u;
        }
        if (!la || lb != la + 0x40) continue;
        la = (la >> 6) * 4;
        if (cb && cb != la) return 0;
        cb = la;
    }
    return cb > d + 8 && cb < 128 ? d | cb << 8 | al << 16 : 0;
}
static uint32_t t_start(const uint8_t *b, uint32_t o)
{
    for (uint32_t k = 0; k < 0x200 && o >= k; k += 2) if ((T16(o - k) & 0xFF00u) == 0xB500u) return o - k;
    return NOFN;
}
// ---- the same with another compiler setting (Tropix, GitHub #17): other registers, the DMA start and the reads of the card's ID are inside larger functions ----
#define TW static __attribute__((section(".twl.text"), noinline))
TW bool t_alt(ndspatch_t *p, uint8_t *b, uint32_t len, uint32_t s, uint32_t l)            // the CPU read: the page address is not in r1, and what holds it and the destination stays alive
{
    uint32_t i0 = NOFN, i1 = NOFN, rd = 16, ra = 0;
    for (uint32_t o = s; o < l; o += 2) {
        uint32_t w = T16(o), to;
        if (i0 == NOFN) { if ((w & 0xFFC0u) == 0x0A00u) { i0 = o; ra = w >> 3 & 7; } continue; }      // lsr rX, rA, #8
        if ((w & 0xFE00u) == 0x5000u) rd = (w >> 3) & 7;                     // str rX, [rD, rI]
        if (rd < 8 && t_isb(w, o, &to) && to > i0 && to < o && (w & 0x0F00u) == 0x0100u) { i1 = o + 2; break; }
    }
    uint32_t e = (i0 + 14 + 3) & ~3u;
    if (i0 == NOFN || i1 == NOFN || e + p->eng9_words * 4 > i1 || rd == 0 || rd == ra) return sdk5(p, b, len, s, l, true);
    T16(i0) = (uint16_t)(0xB400u | 1u << rd | 1u << ra); T16(i0 + 2) = (uint16_t)(0x1C00u | ra << 3); T16(i0 + 4) = (uint16_t)(0x1C01u | rd << 3);      // push {rA, rD}; mov r0, rA; mov r1, rD
    t_blx(b, i0 + 6, e);
    T16(i0 + 10) = (uint16_t)(0xBC00u | 1u << rd | 1u << ra);                // pop {rA, rD}
    T16(i0 + 12) = (uint16_t)(0xE000u | (((i1 - (i0 + 12) - 4) >> 1) & 0x7FF));
    memcpy(b + e, p->eng9, p->eng9_words * 4);
    p->found |= NP_PIO; p->pio_at = p->a9_ram + s;
    return true;
}
TW void t_idf(uint8_t *b, uint32_t s, uint32_t l, uint32_t v)                             // a function that reads the ID. With calls of end functions in it: only the read itself becomes a constant
{
    bool big = false;
    for (uint32_t q = s; q < l; q += 2) if ((T16(q) & 0xFF87u) == 0x4780u) big = true;       // blx rX
    for (uint32_t o = s; big && o + 2 < l; o += 2) {
        uint32_t w = T16(o), r = w >> 8 & 7, x = T16(o + 2), to = 0, k;
        if ((w >> 11) != 9 || ((o + 4) & ~3u) + (w & 0xFF) * 4 != l || (x & 0xFFF8u) != (0x6800u | r << 3)) continue;      // ldr rP, =data port; ldr rV, [rP]
        for (k = o - 2; k + 24 > o && k > s; k -= 2) if (t_isb(T16(k), k, &to) && to < k && to > s + 16) break;               // the loop that waits for the data
        if (k + 24 <= o || k <= s) continue;
        for (uint32_t q = to - 2; q + 16 > to; q -= 2) if ((T16(q) & 0xFFC0u) == 0x6000u) {                                   // str rC, [rR]: the start of the command
            T16(q) = (uint16_t)(0xE000u | (((o - q - 4) >> 1) & 0x7FF)); T16(o + 2) = (uint16_t)(0x1C00u | r << 3 | (x & 7)); A9W(l) = v;
            return;
        }
    }
    t_const(b, s, v);
}
TW void t_inl(ndspatch_t *p, uint8_t *b, uint32_t len)                                     // the DMA start with the page command inside it: found by its use of the read's record
{
    uint32_t pio = p->pio_at - p->a9_ram;
    if (!(p->found & NP_PIO) || (p->found & NP_DMA) || pio >= len || (T16(pio) & 0xFF00u) != 0xB500u) return;
    for (uint32_t l = pio > 0x1000 ? pio - 0x1000 : 0; l + 4 <= len && l < pio + 0x1000; l += 4) {
        if (A9W(l) != 0x04100010u) continue;
        for (uint32_t o = l > 0x400 ? l - 0x400 : 0; o < l; o += 2) {
            if ((T16(o) >> 11) != 9 || ((o + 4) & ~3u) + (T16(o) & 0xFF) * 4 != l) continue;
            uint32_t s = t_start(b, o), ctx = 0, off, q;
            if (s == NOFN || s == pio || !(off = t_end_fields(b, len, s, pio, &ctx))) continue;
            q = (s + 3) & ~3u;
            if (q != s) T16(s) = 0x46C0;
            T16(q) = 0x4778; T16(q + 2) = 0x46C0; end_stub(b + q + 4, ctx, off, p);
            p->found |= NP_DMA | NP_END; p->dma_at = p->a9_ram + s;
            return;
        }
    }
}
static void thumb_card(ndspatch_t *p, uint8_t *b, uint32_t len, bool arm9)
{
    uint32_t page = NOFN;
    for (uint32_t l = 0; (l = next_pool(b, len, l)) != NOFN; l += 4) {
        uint32_t last = NOFN;
        for (uint32_t o = l > 0x400 ? l - 0x400 : 0; o < l; o += 2) {
            if ((T16(o) >> 11) != 9 || ((o + 4) & ~3u) + (T16(o) & 0xFF) * 4 != l) continue;
            uint32_t s = t_start(b, o);
            if (s == NOFN || s == last) continue;
            last = s;
            bool id = false, pg = false, loop = false;
            for (uint32_t q = s; q < l; q += 2) {
                uint32_t w = T16(q), to;
                if (w == 0x202E && T16(q + 2) == 0x0680) id = true;          // B8000000h
                if ((w & 0xF8FFu) == 0x20B8u) id = true;                     // SDK 5
                if ((w >> 11) == 9) { uint32_t a = ((q + 4) & ~3u) + (w & 0xFF) * 4; if (a + 4 <= len && A9W(a) == 0xB8000000u) id = true; }
                if ((w & 0xFFC0u) == 0x0A00u) pg = true;                     // lsr rX, rY, #8: the address
                if (t_isb(w, q, &to) && to < q && to >= s) loop = true;
            }
            if (id && !pg) { t_idf(b, s, l, p->chip_id); p->found |= arm9 ? NP_ID9 : NP_ID7; }
            else if (arm9 && pg && loop) { if (t_pio(b, s, l, p)) { p->found |= NP_PIO; p->pio_at = p->a9_ram + s; } else t_alt(p, b, len, s, l); }
            else if (arm9 && pg) page = s;
        }
    }
    if (page == NOFN) return;
    for (uint32_t o = page > 0x2000 ? page - 0x2000 : 0; o + 4 <= len && o < page + 0x2000; o += 2) {       // who calls the DMA page start: "no DMA"
        uint32_t w = T16(o), x = T16(o + 2);
        if ((w >> 11) != 30 || (x >> 11) != 31) continue;
        uint32_t d = (w & 0x7FF) << 12 | (x & 0x7FF) << 1; if (d & 0x400000u) d |= 0xFF800000u;
        if (o + 4 + d != page) continue;
        uint32_t s = t_start(b, o); bool a1 = false;
        if (s == NOFN) continue;
        for (uint32_t q = s; q < o; q += 2) {                                 // the one that makes the control word (A1000000h)
            uint32_t v = T16(q);
            if ((v & 0xF8FFu) == 0x20A1u) a1 = true;
            if ((v >> 11) == 9) { uint32_t a = ((q + 4) & ~3u) + (v & 0xFF) * 4; if (a + 4 <= len && A9W(a) == 0xA1000000u) a1 = true; }
        }
        if (a1) {
            uint32_t ctx = 0, off = p->found & NP_PIO ? t_end_fields(b, len, s, p->pio_at - p->a9_ram, &ctx) : 0, q = (s + 3) & ~3u;
            if (off) {                                                        // bx pc: ARM code follows (room: up to the function's first literal)
                if (q != s) T16(s) = 0x46C0;
                T16(q) = 0x4778; T16(q + 2) = 0x46C0; end_stub(b + q + 4, ctx, off, p); p->found |= NP_END;
            } else { T16(s) = 0x2000; T16(s + 2) = 0x4770; }
            p->found |= NP_DMA; p->dma_at = p->a9_ram + s;
        }
    }
}
static uint32_t t_spi7(ndspatch_t *p, uint8_t *b, uint32_t len)
{
    uint32_t done = 0;
    for (uint32_t l = 0; l + 4 <= len; l += 4) {
        if (A9W(l) != 0x040001A2u) continue;
        uint32_t s = NOFN, off = 0, kind = 1; bool rec = false, strb = false, cmp = false;
        for (uint32_t o = l > 0x80 ? l - 0x80 : 0; o < l; o += 2) if ((T16(o) >> 11) == 9 && ((o + 4) & ~3u) + (T16(o) & 0xFF) * 4 == l) { s = o; break; }
        if (s == NOFN) continue;
        for (uint32_t k = 0; k < 6 && s >= 2; k++) {
            uint32_t w = T16(s - 2);
            if (w == 0x4770 || w == 0x46C0 || w == 0 || w == 0x0400 || w == 0x0380) break;
            if (!(s & 3) && s >= 8 && A9W(s - 8) == 0xE51FF004u) break;                                              // the linker's long jump and its address (Bejeweled 3)
            s -= 2;
        }
        s = (s + 3) & ~3u;
        for (uint32_t o = s; o < l; o += 2) {
            uint32_t w = T16(o);
            if (!rec && (w & 0xF838u) == 0x6800u) { rec = true; off = (w >> 6 & 31) * 4; }
            if ((w & 0xF800u) == 0x7000u) strb = true;
            if ((w & 0xFFC0u) == 0x4280u) cmp = true;
        }
        kind = strb ? 0 : cmp ? 2 : 1;
        uint32_t back = kind == 0 ? 8 : 4;
        if (!rec || off < back || l - s < 0x20) continue;
        T16(s) = 0x4901; T16(s + 2) = 0x4B02; T16(s + 4) = 0x4718; T16(s + 6) = 0x46C0; A9W(s + 8) = kind | (off - back) << 4; A9W(s + 12) = p->eng7 + 4;
        done |= 1u << kind;
    }
    return done;
}
// The SDK's "send a word to the ARM9": where it finds the queue full (returns -2), into the engine (eng7s.s full7). SDK 2-3: the address of the queue is a constant, its place is free when the code uses 04000184h + 4.
// SDK 4-5: the same steps in fewer instructions; Rd (the word) is saved by the function, so it can keep "full" over the call.
COLD_ARM static bool full7(ndspatch_t *p, uint8_t *b, uint32_t len)
{
    uint32_t *w = (uint32_t *)(void *)b, n = len / 4;
    if (p->eng7 != 0x03700000u) return false;
    for (uint32_t i = 14; i + 10 <= n; i++) {
        uint32_t x = w[i];
        if (x == 0x04000184u) {
            if (w[i + 1] != 0x04000188u || w[i - 14] != 0xE1D110B0u || w[i - 13] != 0xE2111002u || w[i - 12] != 0x0A000002u || w[i - 10] != 0xE3E00001u || w[i - 9] != 0xEA000004u || w[i - 8] != 0xE59D2000u
                || w[i - 7] != 0xE59F1018u || w[i - 6] != 0xE5812000u || w[i - 4] != 0xE3A00000u || w[i - 3] != 0xE28DD004u) continue;
            w[i - 7] = 0xE59F1014u; w[i - 6] = 0xE5812004u;                                                     // ldr r1, =04000184h; str r2, [r1, #4]
            w[i - 10] = 0xE28FE014u; w[i - 9] = 0xE59FF020u; w[i + 1] = p->eng7 + 16;                              // add lr, pc, #14h (the function's end); ldr pc, =engine
            return true;
        }
        if ((x & 0xFFF0FFFFu) != 0xE1D010B0u || w[i + 1] != 0xE3110002u || w[i + 2] != 0x0A000002u || w[i + 4] != 0xE3E00001u || w[i + 5] != 0xEA000002u || w[i + 8] != 0xE3A00000u) continue;
        uint32_t rb = x >> 16 & 15, rd = w[i + 6] >> 12 & 15, bl = w[i + 3];
        if (w[i + 6] != (0xE5800004u | rb << 16 | rd << 12) || rd < 4 || bl >> 24 != 0xEB || w[i + 9] >> 16 != 0xE8BD || !(w[i + 9] >> rd & 1)) continue;
        w[i + 1] = 0xE2111002u; w[i + 2] = 0x05800004u | rb << 16 | rd << 12; w[i + 3] = 0xE1A00001u | rd << 12;      // ands r1, r1, #2; streq Rd, [Rb, #4]; mov Rd, r1
        w[i + 4] = 0xEB000000u | ((bl - 1) & 0xFFFFFFu); w[i + 5] = 0xE1B00000u | rd;                              // bl (interrupts as before); movs r0, Rd
        w[i + 6] = 0x128FE004u; w[i + 7] = 0x13A0C637u; w[i + 8] = 0x128CF010u;                                    // full: addne lr, pc, #4; movne r12, #03700000h; addne pc, r12, #16
        return true;
    }
    return false;
}
// "swi 6; bx lr" (Thumb): the halt call of the idle thread; "swi 3; bx lr": the wait loop call. The two unused calls before it (swi 4, swi 5) give the room for two long jumps.
static bool idle7(ndspatch_t *p, uint8_t *b, uint32_t len)
{
    static const uint8_t sig[] = { 0x02, 0x4A, 0x94, 0x46, 0x00, 0x22, 0x04, 0xDF, 0x70, 0x47 };
    for (uint32_t h = 26; h + 4 <= len; h += 2) {
        if (*(uint32_t *)(void *)(b + (h & ~3u)) == 0 || b[h] != 0x06 || b[h + 1] != 0xDF || b[h + 2] != 0x70 || b[h + 3] != 0x47) continue;
        uint32_t a = (h - 22 + 3) & ~3u; bool m = false;
        for (uint32_t d = 18; d <= 24 && d <= h; d += 2) if (!memcmp(b + h - d, sig, sizeof sig)) m = true;
        if (!m) continue;
        if (b[h - 26] != 0x03 || b[h - 25] != 0xDF || b[h - 24] != 0x70) continue;                                     // "swi 3; bx lr"
        for (uint32_t k = 0; k < 2; k++) {
            *(uint16_t *)(void *)(b + a + 4 * k) = 0x4B01; *(uint16_t *)(void *)(b + a + 4 * k + 2) = 0x4718;          // ldr r3, [pc, #4]; bx r3
            A9W(a + 8 + 4 * k) = p->eng7 + 8 * k;
        }
        *(uint16_t *)(void *)(b + h - 26) = (uint16_t)(0xE000u | (((a + 4 - (h - 26) - 4) >> 1) & 0x7FF));
        *(uint16_t *)(void *)(b + h) = (uint16_t)(0xE000u | (((a - h - 4) >> 1) & 0x7FF));                           // b
        return true;
    }
    return false;
}
// The SDK's set-up of MPU region 1 (main RAM, 4 MB): its value is one constant in the program. 16 MB: the engine above the 4 MB stays reachable at all times,
// also when the game does the set-up again (Zoo Tycoon: later than the first card read).
// The SDK function "the cartridge bus to the ARM9": the engine does it, then it answers direct card reads (eng9.c lock).
static __attribute__((section(".twl.text"), noinline)) void lock_fn(ndspatch_t *p, uint8_t *b, uint32_t len)
{
    static const uint32_t f[6] __attribute__((section(".twl.rodata"))) = { 0xE59F100Cu, 0xE1D100B0u, 0xE3C00B02u, 0xE1C100B0u, 0xE12FFF1Eu, 0x04000204u };
    static const uint32_t t[6] __attribute__((section(".twl.rodata"))) = { 0xE59F0008u, 0xEE060F11u, 0xE59FF004u, 0xE1A00000u, 0x0200002Fu, 0x02F9000Cu };   // MPU region 1: 16 MB; to the engine
    (void)len;
    if (lock_at == NOFN) return;
    for (uint32_t k = 0; k < 6; k++) if (A9W(lock_at + k * 4) != f[k]) return;
    for (uint32_t k = 0; k < 6; k++) A9W(lock_at + k * 4) = t[k];
    p->found |= NP_LOCK;
}
// T292, SDK 5: OS_InitArenaEx makes MPU region 1 (main RAM) 4 MB with "mov r2, #2Ah" for region 1, not with the constant of mpu_const(); the engine is above. A read can be on its way then, and its interrupt
// enters the engine: 16 MB. ARM or Thumb, exactly one place in each of 16 SDK 5 programs, none in 607 older ones.
static __attribute__((section(".twl.text"), noinline)) void scan9(ndspatch_t *p, uint8_t *b, uint32_t len)
{
    uint32_t mn = 0, *mp = 0, *e = (uint32_t *)(void *)(b + (len & ~3u));
    pool_b = b; pool_n = 0; lock_at = NOFN;
    for (uint32_t *q = (uint32_t *)(void *)b; (q = (uint32_t *)hit(q, e, K9)) < e; q++) {
        uint32_t x = *q, o = (uint32_t)((uint8_t *)q - b), m = 0;
        if (x == 0x04100010u) { if (pool_n < POOLS) pool_at[pool_n] = o; pool_n++; }
        else if (x == 0x0200002Bu) { mp = q; mn++; }                          // SDK 2-4: MPU region 1, 4 MB
        else if (x == 0xE3C00B02u) { if (lock_at == NOFN && o >= 8 && o + 16 <= len && q[-2] == 0xE59F100Cu && q[-1] == 0xE1D100B0u && q[1] == 0xE1C100B0u && q[2] == 0xE12FFF1Eu && q[3] == 0x04000204u) lock_at = o - 8; }
        else if (o < 12 || o + 32 >= len) { }
        else if (x == 0xE3A0202Au) {                                          // SDK 5, ARM (T292)
            for (int k = -3; k <= 3; k++) m |= (q[k] == 0xE3A00001u) | (q[k] == 0xE3A01402u) << 1;
            if (m == 3) { *q = 0xE3A0202Eu; p->found |= NP_REG1; }
        } else {                                                             // SDK 5, Thumb
            uint16_t *w = (uint16_t *)(void *)q + ((x & 0xFFFF) != 0x222A);
            if (w[-1] == 0x0621 && w[-2] == 0x2001 && (w[1] & 0xF800) == 0xF000) { w[0] = 0x222E; p->found |= NP_REG1; }
        }
    }
    if (mn == 1) *mp = 0x0200002Fu;
}
// T282: SDK 2-4, ARM: "lsr r0, r1, #8; orr r0, #B7000000h; lsl r1, r1, #24; bl command; control register" in the function that starts a DMA page (one of 7 frames in 574 games):
// the engine takes this place. The DMA start before it, the interrupt handler and the end functions stay the game's own.
static __attribute__((section(".twl.text"), noinline)) bool arm_irq(ndspatch_t *p, uint8_t *b, uint32_t len, uint32_t rd, uint32_t ps)
{
    uint32_t o, q, e, t = 0;
    if (rd == NOFN || ps == NOFN || p->eng9_words != 10) return false;
    for (o = ps; o < ps + 0x60; o += 4) if (A9W(o) == 0xE1A00421u && A9W(o + 4) == 0xE38004B7u && A9W(o + 8) == 0xE1A01C01u && (A9W(o + 12) >> 24) == 0xEB) { t = (A9W(o + 24) & 0x0FF00FFFu) == 0x05800000u ? o + 28 : (A9W(o + 28) & 0x0FF00FFFu) == 0x05800000u ? o + 32 : 0; break; }    // up to the start of the command
    e = fn_end(b, len, rd);
    if (!t || !patch_pio(b, rd, e, NOFN, p)) return false;
    for (q = rd; q < e && !(A9W(q) == p->eng9[0] && A9W(q + 4) == p->eng9[1] && A9W(q + 8) == p->eng9[2]); q += 4) { }
    for (uint32_t k = q; k < q + 40; k += 4) if (A9W(k) == p->eng9_ram) A9W(k) = p->eng9_ram + 16;
    A9W(o) = 0xE1A00001u; A9W(o + 4) = arm_b(o + 4, q, true); A9W(o + 8) = arm_b(o + 8, t, false);
    p->pio_at = p->a9_ram + rd; p->dma_at = p->a9_ram + ps; p->found |= NP_PIO | NP_DMA | NP_CIRQ;
    return true;
}
__attribute__((section(".twl.text"), noinline)) void nds_patch(ndspatch_t *p)
{
    { extern unsigned long rep_info; uint32_t *m = nds_modparams(p->a9, p->a9_len & ~3u); rep_info = m ? m[6] : 0; }      // T302: the SDK version for a report
    uint8_t *b = p->a9;
    uint32_t len = p->a9_len & ~3u, at[2] = { NOFN, NOFN }, dma = NOFN, de = 0;
    p->found = 0;
    scan9(p, b, p->a9_len);
    each_fn(p, b, len, 0x04100010u, sort9, at);
    if (at[1] != NOFN)                                   // the function that decides about DMA calls the page start
        for (uint32_t o = at[1] > 0x4000 ? at[1] - 0x4000 : 0; o + 4 <= len && o < at[1] + 0x4000; o += 4) {
            if ((A9W(o) >> 24) != 0xEB || b_target(o, A9W(o)) != at[1]) continue;
            uint32_t s = fn_start(b, o), e = s == NOFN ? 0 : fn_end(b, len, s);
            if (s != NOFN && (fn_props(b, s, e) & P_A1)) { dma = s; de = e; }
        }
    if (!arm_irq(p, b, len, at[0], at[1]) && at[0] != NOFN && dma != NOFN) {
        p->pio_at = p->a9_ram + at[0]; p->dma_at = p->a9_ram + dma;
        uint32_t ctx = 0, off = end_fields(b, len, dma, de, at[0], &ctx), n = off ? 40 : 8;
        if (off && dma + n + p->eng9_words * 4 > de) { off = 0; n = 8; }
        if (dma + n + p->eng9_words * 4 > de) p->found |= NP_NOROOM;
        else if (patch_pio(b, at[0], fn_end(b, len, at[0]), dma + n, p)) {
            p->found |= NP_PIO | NP_DMA;
            if (off) {                                                       // the engine looks at the read's end function, then says "no DMA possible"
                end_stub(b + dma, ctx, off, p); p->found |= NP_END;
            } else { A9W(dma) = 0xE3A00000u; A9W(dma + 4) = 0xE12FFF1Eu; }   // "no DMA possible": the CPU read does it
            memcpy(b + dma + n, p->eng9, p->eng9_words * 4);
        }
    }
    if (!(p->found & NP_PIO) && at[0] != NOFN && dma == NOFN && patch_pio(b, at[0], fn_end(b, len, at[0]), NOFN, p)) { p->found |= NP_PIO; p->pio_at = p->a9_ram + at[0]; }
    if (!(p->found & NP_PIO)) thumb_card(p, b, len, true);
    if (p->found & NP_PIO) { t_inl(p, b, len); lock_fn(p, b, len); }
    b = p->a7; len = p->a7_len & ~3u;
    each_fn(p, b, len, 0x04100010u, sort7, 0);
    if (!(p->found & NP_ID7)) thumb_card(p, b, len, false);
    if (spi7(p, b, len) == 7 || t_spi7(p, b, len) == 7) p->found |= NP_SPI;
    if (idle7(p, b, len)) p->found |= NP_IDLE;
    if (full7(p, b, len)) p->found |= NP_FULL;
    // The start code looks for a mirror of the RAM 4 MB lower; none (16 MB open): "8 MB developer console". Say 4 MB.
    for (uint32_t o = 0; o + 64 <= len && o < 0x1000; o += 4)
        if (A9W(o) == 0xE2423501u)                                           // sub r3, r2, #400000h
            for (uint32_t k = o + 4; k < o + 96; k += 4) {
                if (k < o + 60 && A9W(k) == 0x13A00002u) { A9W(k) = 0x13A00001u; p->found |= NP_MEM; }
                if (A9W(k) == 0xE3A00004u && A9W(k - 4) == 0xE282340Bu) { A9W(k) = 0xE3A00001u; p->found |= NP_MEM; }   // SDK 5: "16 MB, a DSi"
            }
}

uint32_t *nds_modparams(uint8_t *b, uint32_t len)
{
    for (uint32_t o = 28; o + 8 <= len; o += 4) if (A9W(o) == 0xDEC00621u && A9W(o + 4) == 0x2106C0DEu) return &A9W(o - 28);
    return 0;
}
// Backward LZ: footer at the end of the packed module: {length to the start of the packed part | header length << 24, extra size}.
COLD_ARM static bool unlz(const uint8_t *s, const uint8_t *stop, uint8_t *d)                 // backwards, from the end of the program to its unpacked part
{
    const uint8_t *top = d;
    while (s > stop) {
        uint32_t f = (uint32_t)*--s << 24;
        for (uint32_t k = 8; k && s > stop; k--, f <<= 1) {
            if (!(f & 0x80000000u)) { *--d = *--s; continue; }
            if (s < stop + 2) return false;
            uint32_t v = (uint32_t)s[-1] << 8 | s[-2], n = (v >> 12) + 3, o = (v & 0xFFF) + 3;
            s -= 2;
            if (d < stop + n || d - 1 + o >= top) return false;
            const uint8_t *r = d + o;
            if (n & 1) *--d = *--r;
            for (n >>= 1; n; n--) { uint32_t x = *--r; *--d = (uint8_t)x; x = *--r; *--d = (uint8_t)x; }
        }
    }
    return true;
}
bool nds_unpack9(uint8_t *b, uint32_t *len, uint32_t room, uint32_t ram)
{
    uint32_t *m = nds_modparams(b, *len & ~3u);
    if (!m || !m[5]) return true;                                            // not packed
    uint32_t end = m[5] - ram;
    if (m[5] <= ram || end > *len || end < 8) return false;
    uint32_t foot = A9W((end - 8) & ~3u), inc = A9W((end - 4) & ~3u), hl = foot >> 24, cl = foot & 0xFFFFFFu;
    if (hl < 8 || cl > end || cl < hl || end + inc > room) return false;
    if (!unlz(b + end - hl, b + end - cl, b + end + inc)) return false;
    m[5] = 0;                                                                // the game's start code: nothing to unpack
    if (end + inc > *len) *len = end + inc;
    return true;
}
