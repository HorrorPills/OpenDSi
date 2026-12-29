// OpenDSi GBA core: HLE BIOS. Clean-room code. No BIOS dump is used.
// Function behavior from the public GBATEK "BIOS Functions" chapter.
#include <string.h>
#include "gba.h"

#if defined(ARM9) && defined(__NDS__)
#pragma GCC optimize("O3", "no-tree-loop-distribute-patterns")  // hot: BIOS calls (CpuSet, LZ77, Div)
#endif

// IRQ handler at 0x128, reached from the vector at 0x18. Hand-assembled ARM (GBATEK):
//   stmfd sp!,{r0-r3,r12,lr}; mov r0,#0x04000000; add lr,pc,#0
//   ldr pc,[r0,#-4]            ; user handler pointer at 0x03FFFFFC
//   ldmfd sp!,{r0-r3,r12,lr}; subs pc,lr,#4
static const u32 irq_stub[] = {
    0xE92D500F, 0xE3A00301, 0xE28FE000, 0xE510F004, 0xE8BD500F, 0xE25EF004,
};

void gba_bios_init(gba_t *g)
{
    memset(g->bios, 0, GBA_BIOS_SIZE);
    static const u32 vector = 0xEA000042;       // 0x18: b 0x128 (the handler, as on hardware)
    memcpy(&g->bios[0x18], &vector, 4);
    memcpy(&g->bios[0x128], irq_stub, sizeof(irq_stub));
}

#define BIOS_IF(g) (*(u16 *)&(g)->iwram[0x7FF8])     // writers mark page 0x7F00 (gba_rmark)

// ------------------------------------------------------------- helpers ---
static void cpu_set(gba_t *g, u32 src, u32 dst, u32 ctl, bool fast)
{
    u32 count = ctl & 0x1FFFFF;
    bool fill = ctl & (1 << 24);
    bool word = fast || (ctl & (1 << 26));
    if (fast) count = (count + 7) & ~7u;
    // A source start or end in the BIOS area (0x00000000-0x01FFFFFF, also as
    // seen through bits 25-27): the BIOS does nothing (GBATEK CpuSet).
    u32 bytes = fill ? (word ? 4 : 2) : count * (word ? 4 : 2);
    if (!(src & 0x0E000000) || !((src + bytes - 1) & 0x0E000000)) { GBA_CYC(g, 8); return; }
    // The BIOS reads with LDM (32-bit: the address bits 0-1 are ignored,
    // except by the 8-bit SRAM bus, which gba_read32 sees unaligned) or LDRH
    // (16-bit: an odd address gives the halfword rotated, i.e. its high byte).
    if ((word || !(src & 1)) &&
        gba_copy_plain(g, word ? src & ~3u : src & ~1u, word ? dst & ~3u : dst & ~1u, count, word, fill)) {
        GBA_CYC(g, count * 2);                                  // bulk: same result as the loops below
        return;
    }
    if (word) {                         // (the 8-bit SRAM bus also writes at the exact address)
        u32 v = gba_read32(g, src);
        for (u32 i = 0; i < count; i++) {
            if (!fill) v = gba_read32(g, src + 4 * i);
            gba_write32(g, dst + 4 * i, v);
        }
    } else {
        u16 v = gba_read16(g, src);
        if (src & 1) v >>= 8;
        for (u32 i = 0; i < count; i++) {
            if (!fill) { v = gba_read16(g, src + 2 * i); if (src & 1) v >>= 8; }
            gba_write16(g, dst + 2 * i, v);
        }
    }
    GBA_CYC(g, count * 2);
}

// Output writer: WRAM gets bytes, VRAM needs 16-bit units.
typedef struct { gba_t *g; u32 dst; bool vram; u16 hold; int have; } out_t;
static inline __attribute__((always_inline)) void out_byte(out_t *o, u8 b)
{
    if (!o->vram) { gba_write8(o->g, o->dst++, b); return; }
    if (!o->have) { o->hold = b; o->have = 1; return; }
    gba_write16(o->g, o->dst, (u16)(o->hold | (b << 8)));
    o->dst += 2;
    o->have = 0;
}

// Long BIOS calls (a 24-bit size: up to 16 MB of output, e.g. Froggers
// Adventures' LZ77 from address 0, 14.9 MB): the frontend's progress hook
// (DSi: the watchdog beat), called every 16 K steps. Not part of the state.
void (*gba_long_beat)(void);
#define LONG_BEAT(t) do { if (gba_long_beat && !(++(t) & 0x3FFF)) gba_long_beat(); } while (0)

u8 *gba_out_span(gba_t *g, u32 a, u32 bytes, bool half);
void gba_out_done(gba_t *g, u32 a, u32 bytes, u32 writes);
const u8 *gba_in_seg(gba_t *g, u32 a, u32 *left);

// T350: LZ77 straight into the target memory. A work area (LZ_AREA bytes) holds the last LZ_N bytes and the next LZ_N; full
// parts go to the target in blocks. Same bytes, marks and write count as the loop in lz77_all. A copy that starts before the first
// byte reads the memory before the target, as the BIOS does. false: nothing changed (target not in one plain piece, or the source
// can lie in the target).
#ifdef __NDS__
#define LZ_HOT __attribute__((section(".twlz.text"), noinline, target("arm"), optimize("O2")))
#define LZ_COLD __attribute__((section(".twlz.text"), noinline, target("thumb"), optimize("Os")))
// n bytes, upwards; d and s have the same place in a word
__attribute__((naked, used, noinline, section(".twlz.text"), target("arm"))) static void lz_move(u8 *d, const u8 *s, u32 n)
{
    __asm__ volatile(
        "1: tst r0, #3\n beq 2f\n subs r2, r2, #1\n ldrcsb r3, [r1], #1\n strcsb r3, [r0], #1\n bhi 1b\n bxls lr\n"
        "2: subs r2, r2, #32\n bcc 4f\n stmfd sp!, {r4-r9, lr}\n"
        "3: ldmia r1!, {r3-r9, r12}\n subs r2, r2, #32\n stmia r0!, {r3-r9, r12}\n bcs 3b\n ldmfd sp!, {r4-r9, lr}\n"
        "4: adds r2, r2, #28\n bcc 6f\n"
        "5: ldr r3, [r1], #4\n subs r2, r2, #4\n str r3, [r0], #4\n bcs 5b\n"
        "6: adds r2, r2, #4\n bxeq lr\n"
        "7: ldrb r3, [r1], #1\n subs r2, r2, #1\n strb r3, [r0], #1\n bne 7b\n bx lr\n");
}
#else
#define LZ_HOT __attribute__((noinline))
#define LZ_COLD __attribute__((noinline))
static void lz_move(u8 *d, const u8 *s, u32 n) { while (n--) *d++ = *s++; }
#endif
#define LZ_N 960u
#define LZ_AREA (2 * LZ_N + 224)          // place of the target in a cache line (31), a group writes at most 8 * 18 bytes, + 3 of the last copy
_Static_assert(LZ_AREA + 31 <= GBA_SCRATCH_SIZE, "work area");
#ifdef __NDS__
__attribute__((section(".twl.bss"))) u8 *gba_lz_buf;      // fast memory for it (xlate.c nwx_init), or NULL: the scratch buffer
#else
u8 *gba_lz_buf;
#endif
static inline __attribute__((always_inline)) u8 *lz_area(gba_t *g, const u8 *dh) { return (u8 *)(((uintptr_t)(gba_lz_buf ? gba_lz_buf : g->scratch) + 31) & ~(uintptr_t)31) + ((uintptr_t)dh & 31); }
typedef struct { u8 *stop; const u8 *lo; uintptr_t far; u8 *dh, *n0; u32 done, dst; gba_t *g; } lz_t;       // (lz_run knows the order)
__attribute__((used)) LZ_COLD static u8 *lz_early(const lz_t *z, u8 *d, u32 disp, u32 len)       // a copy that starts before the first byte
{
    for (; len; len--, d++) {
        s32 o = (s32)(z->done + (u32)(d - z->n0)) - (s32)disp;
        *d = o < 0 ? gba_read8(z->g, z->dst + (u32)o) : d - disp >= z->lo ? d[-(s32)disp] : z->dh[o];
    }
    return d;
}
// Groups from *p on until p >= pe or the work area is full (d >= stop); the last one may write more than asked for: into the work area only.
#ifdef __NDS__
__attribute__((naked, used, noinline, section(".twlz.text"), target("arm"), aligned(32))) static const u8 *lz_run(const u8 *p, const u8 *pe, u8 **dp, const lz_t *z)
{   // r0 p, r1 pe, r2 d, r3 stop, r4 the flags (a 1 behind the last one), r5 lo, r6 far, lr dh
    __asm__ volatile(
        " stmfd sp!, {r2-r11, lr}\n ldr r2, [r2]\n ldmia r3, {r3, r5, r6, lr}\n"
        "1: ldrb r4, [r0], #1\n movs r4, r4, lsl #24\n beq 8f\n orr r4, r4, #0x800000\n"
        "2: movs r4, r4, lsl #1\n ldrccb r7, [r0], #1\n strccb r7, [r2], #1\n bcc 2b\n beq 9f\n"                    // single bytes
        "3: ldrb r7, [r0], #1\n ldrb r8, [r0], #1\n and r9, r7, #15\n add r10, r2, r7, lsr #4\n orr r9, r8, r9, lsl #8\n add r10, r10, #3\n"   // r9 distance - 1, r10 the end
        " sub r7, r2, r9\n cmp r7, r5\n bls 6f\n cmp r9, #3\n bcc 5f\n"                                               // r7 = q + 1
        "4: ldrb r8, [r7, #-1]\n ldrb r9, [r7]\n ldrb r11, [r7, #1]\n ldrb r12, [r7, #2]\n add r7, r7, #4\n"
        " strb r8, [r2]\n strb r9, [r2, #1]\n strb r11, [r2, #2]\n strb r12, [r2, #3]\n add r2, r2, #4\n cmp r2, r10\n bcc 4b\n"
        "44: mov r2, r10\n movs r4, r4, lsl #1\n ldrccb r7, [r0], #1\n strccb r7, [r2], #1\n bcc 2b\n bne 3b\n"
        "9: cmp r0, r1\n cmpcc r2, r3\n bcc 1b\n ldr r1, [sp]\n str r2, [r1]\n ldmfd sp!, {r2-r11, pc}\n"
        "5: ldrb r8, [r7, #-1]!\n cmp r9, #2\n ldrneb r11, [r7, r9]\n beq 55f\n"                                      // distance 1, 2
        "54: strb r8, [r2]\n strb r11, [r2, #1]\n strb r8, [r2, #2]\n strb r11, [r2, #3]\n add r2, r2, #4\n cmp r2, r10\n bcc 54b\n b 44b\n"
        "55: ldrb r11, [r7, #1]\n ldrb r12, [r7, #2]\n"                                                               // distance 3
        "56: strb r8, [r2], #1\n strb r11, [r2], #1\n strb r12, [r2], #1\n cmp r2, r10\n bcc 56b\n b 44b\n"
        "6: add r7, r7, r6\n cmp r7, lr\n bhi 4b\n"                                                                   // older than the work area: from the target
        " stmfd sp!, {r0, r1, r3, lr}\n mov r1, r2\n add r2, r9, #1\n sub r3, r10, r1\n ldr r0, [sp, #20]\n ldr r12, 7f\n mov lr, pc\n bx r12\n"
        " ldmfd sp!, {r0, r1, r3, lr}\n b 44b\n"
        "7: .word lz_early\n"
        "8: ldrb r7, [r0]\n ldrb r8, [r0, #1]\n ldrb r9, [r0, #2]\n ldrb r10, [r0, #3]\n strb r7, [r2]\n strb r8, [r2, #1]\n strb r9, [r2, #2]\n strb r10, [r2, #3]\n"
        " ldrb r7, [r0, #4]\n ldrb r8, [r0, #5]\n ldrb r9, [r0, #6]\n ldrb r10, [r0, #7]\n strb r7, [r2, #4]\n strb r8, [r2, #5]\n strb r9, [r2, #6]\n strb r10, [r2, #7]\n"
        " add r0, r0, #8\n add r2, r2, #8\n b 9b\n");
}
#else
static const u8 *lz_run(const u8 *p, const u8 *pe, u8 **dp, const lz_t *z)
{
    u8 *d = *dp;
            do {                // groups; the last one may write more than asked for: into the work area only
        u32 f = *p++;
        if (!f) {
            u32 a = p[0], b = p[1], c = p[2], e = p[3];
            d[0] = (u8)a; d[1] = (u8)b; d[2] = (u8)c; d[3] = (u8)e;
            a = p[4]; b = p[5]; c = p[6]; e = p[7];
            d[4] = (u8)a; d[5] = (u8)b; d[6] = (u8)c; d[7] = (u8)e;
            d += 8; p += 8;
            continue;
        }
        f = f << 24 | 0x800000u;
        do {
            if (!(f & 0x80000000u)) { *d++ = *p++; continue; }
            u32 b1 = p[0], b2 = p[1], len = (b1 >> 4) + 3, disp = ((b1 & 15) << 8 | b2) + 1;
            const u8 *q = d - disp;
            u8 *const e = d + len;
            p += 2;
            if (q < z->lo) {
        q = (const u8 *)((uintptr_t)q + z->far);
        if (__builtin_expect(disp > z->done + (u32)(d - z->n0), 0)) { d = lz_early(z, d, disp, len); continue; }
            } else if (disp < 4) {
        u32 a = q[0], b = q[disp >> 1];
        if (disp == 3) { u32 c = q[2]; do { d[0] = (u8)a; d[1] = (u8)b; d[2] = (u8)c; d += 3; } while (d < e); }
        else do { d[0] = (u8)a; d[1] = (u8)b; d[2] = (u8)a; d[3] = (u8)b; d += 4; } while (d < e);
        d = e;
        continue;
            }
            do {
        u32 a = q[0], b = q[1], c = q[2], w = q[3];
        q += 4;
        d[0] = (u8)a; d[1] = (u8)b; d[2] = (u8)c; d[3] = (u8)w;
        d += 4;
            } while (d < e);
            d = e;
        } while ((f <<= 1) != 0x80000000u);
    } while (p < pe && d < z->stop);
    *dp = d;
    return p;
}
#endif
LZ_HOT static bool lz77_fast(gba_t *g, u32 src, u32 dst, u32 size, bool vram)
{
    u8 *const dh = gba_out_span(g, dst, size, vram);
    if (!dh || !size) return false;
    u32 sr = src >> 24, left = 0, beat = 0;
    if (sr != 2 && sr != 3 && (sr < 8 || sr > 0xC)) return false;
    if (sr < 4) {
        u32 most = size + (size >> 3) + 32;                     // a stream is at most 9/8 of its output
        const u8 *s = gba_in_seg(g, src, &left);
        if (most > left || (s < dh + size && dh < s + most)) return false;
        left = 0;
    }
    u8 *const n0 = lz_area(g, dh) + LZ_N, *d = n0;
    lz_t z = { n0, n0, 0, dh, n0, 0, dst, g };
    const u8 *sp = NULL;
    for (;;) {
        const u32 rest = size - z.done;
        u8 *const stop = n0 + (rest < LZ_N ? rest : LZ_N);
        z.stop = stop; z.far = (uintptr_t)dh + z.done - (uintptr_t)n0;       // far: work area -> target
        while (d < stop) {
            u8 tmp[17];
            const u8 *p, *pe;
            if (left < 17) sp = gba_in_seg(g, src, &left);
            const bool edge = left < 17;                        // one group (at most 17 bytes) can cross the end of the piece
            if (edge) {
                u32 f = tmp[0] = gba_read8(g, src), n = 8;
                for (; f; f &= f - 1) n++;
                for (u32 i = 1; i <= n; i++) tmp[i] = gba_read8(g, src + i);
                p = tmp; pe = tmp + 1;
            } else { p = sp; pe = sp + left - 16; }
            const u8 *const p0 = p;
            p = lz_run(p, pe, &d, &z);
            u32 used = (u32)(p - p0);
            src += used;
            if (edge) left = 0;
            else { sp += used; left -= used; }
        }
        if (rest <= LZ_N) { lz_move(dh + z.done, n0, vram ? rest - (size & 1) : rest); break; }     // 16-bit writes: an odd last byte is never written
        lz_move(dh + z.done, n0, LZ_N);
        lz_move(n0 - LZ_N, n0, (u32)(d - n0));
        d -= LZ_N; z.done += LZ_N; z.lo = n0 - LZ_N;
        if (gba_long_beat && !(++beat & 63)) gba_long_beat();
    }
    if (vram) size &= ~1u;
    gba_out_done(g, dst, size, vram ? size >> 1 : size);
    return true;
}
LZ_COLD static void lz77_all(gba_t *g, u32 src, u32 dst, bool vram)
{
    u32 beat = 0;
    u32 hdr = gba_read32(g, src);
    u32 size = hdr >> 8, done = 0;
    src += 4;
    out_t o = { g, dst, vram, 0, 0 };
    // Keep a copy of output for back-references (VRAM writes are 16-bit).
    // GBA LZ77: displacement <= 4096, so a 4 KB ring is enough (was 256 KB
    // of static memory); it lives in the shared GBA scratch buffer.
    if (lz77_fast(g, src, dst, size, vram)) { GBA_CYC(g, size * 3); return; }
    u8 *win = g->scratch;
    while (done < size) {
        LONG_BEAT(beat);
        u8 flags = gba_read8(g, src++);
        for (int i = 0; i < 8 && done < size; i++, flags <<= 1) {
            if (flags & 0x80) {
                u8 b1 = gba_read8(g, src++), b2 = gba_read8(g, src++);
                u32 len = (b1 >> 4) + 3, disp = (((b1 & 15) << 8) | b2) + 1;
                for (u32 k = 0; k < len && done < size; k++, done++) {
                    u8 v = win[(done - disp) & 0xFFF];
                    win[done & 0xFFF] = v;
                    out_byte(&o, v);
                }
            } else {
                u8 v = gba_read8(g, src++);
                win[done & 0xFFF] = v;
                out_byte(&o, v);
                done++;
            }
        }
    }
    GBA_CYC(g, size * 3);
}
static __attribute__((noinline)) void lz77(gba_t *g, u32 src, u32 dst, bool vram)
{
    lz77_all(g, src, dst, vram);
#ifdef __NDS__
    __asm__ volatile("b 1f\n .space 2046\n 1:");                       // T350: the old place and size
#endif
}

// T243: RLE, difference filters and Huffman straight into the target memory, as lz77_direct (they went through the bus for every
// unit). Same bytes, marks and write counts. false: nothing done, the loops below do it.
#ifdef __NDS__
#define BIOS_COLD __attribute__((section(".latez"), noinline, target("arm")))
#define BIOS_BSS __attribute__((section(".bzz,\"aw\",%nobits@")))
#else
#define BIOS_COLD __attribute__((noinline))
#define BIOS_BSS
#endif
typedef struct { gba_t *g; const u8 *p; u32 left, a; } in_t;
static inline u8 in_byte(in_t *s)
{
    if (!s->left && !(s->p = gba_in_seg(s->g, s->a, &s->left))) { s->left = 0; return gba_read8(s->g, s->a++); }
    s->left--; s->a++;
    return *s->p++;
}
// Source of at most `most` bytes: Game Pak, or RAM in one piece that the target does not touch.
static inline __attribute__((always_inline)) bool in_plain(gba_t *g, u32 src, u32 most, const u8 *dh, u32 size)
{
    u32 r = src >> 24, left;
    if (r - 8 <= 4) return true;
    if (r != 2 && r != 3) return false;
    const u8 *s = gba_in_seg(g, src, &left);
    return most <= left && !(s < dh + size && dh < s + most);
}
LZ_HOT static bool rle_fast(gba_t *g, u32 src, u32 dst, bool vram)          // T350: as lz77_fast
{
    u32 size = gba_read32(g, src) >> 8;
    src += 4;
    u8 *const dh = gba_out_span(g, dst, size, vram);
    if (!dh || !size || !in_plain(g, src, 2 * size + 2, dh, size)) return false;
    u8 *const n0 = lz_area(g, dh), *d = n0;                     // a block writes at most 130 bytes, + 3
    const u8 *p = NULL;
    u32 beat = 0, left = 0;
    for (u32 done = 0;; done += LZ_N) {
        const u32 rest = size - done;
        u8 *const stop = n0 + (rest < LZ_N ? rest : LZ_N);
        while (d < stop) {
            u8 tmp[132];
            if (left < 132) p = gba_in_seg(g, src, &left);
            const u8 *s = p;
            const bool edge = left < 132;                       // one block can cross the end of the piece
            u32 f = edge ? gba_read8(g, src) : *p, len = (f & 0x7F) + 1, used = f & 0x80 ? 2 : len + 1;
            if (edge) { for (u32 i = 1; i < used; i++) tmp[i] = gba_read8(g, src + i); s = tmp; }
            src += used;
            if (edge) left = 0; else { p += used; left -= used; }
            s++;
            u8 *const e = d + len + (f & 0x80 ? 2 : 0);
            if (f & 0x80) {
                u32 v = *s;
                do { d[0] = (u8)v; d[1] = (u8)v; d[2] = (u8)v; d[3] = (u8)v; d += 4; } while (d < e);
            } else do {
                u32 a = s[0], b = s[1], c = s[2], w = s[3];
                s += 4;
                d[0] = (u8)a; d[1] = (u8)b; d[2] = (u8)c; d[3] = (u8)w;
                d += 4;
            } while (d < e);
            d = e;
        }
        if (rest <= LZ_N) { lz_move(dh + done, n0, vram ? rest - (size & 1) : rest); break; }      // 16-bit writes: an odd last byte is never written
        lz_move(dh + done, n0, LZ_N);
        lz_move(n0, n0 + LZ_N, (u32)(d - n0) - LZ_N);
        d -= LZ_N;
        if (gba_long_beat && !(++beat & 63)) gba_long_beat();
    }
    if (vram) size &= ~1u;
    gba_out_done(g, dst, size, vram ? size >> 1 : size);
    return true;
}
#ifdef __NDS__
__attribute__((naked, used, noinline, section(".latez"), target("arm"))) static void rle_place(void) { __asm__ volatile(".space 1016"); }      // T350: the place of the old unpacker (nothing behind it moves)
#endif
BIOS_COLD static bool diff_direct(gba_t *g, u32 src, u32 dst, int unit, bool vram)
{
    u32 size = gba_read32(g, src) >> 8;
    src += 4;
    u32 n = unit == 1 ? size : (size + 1) & ~1u, prev = 0, beat = 0;
    if (unit != 1 && ((src | dst) & 1)) return false;
    u8 *const dh = gba_out_span(g, dst, n, vram || unit != 1);
    if (!dh || !size || !in_plain(g, src, n, dh, n)) return false;
    in_t s = { g, NULL, 0, src };
    if (unit == 1) {
        u8 *d = dh, *const end = dh + n, last = end[-1];
        while (d < end) { LONG_BEAT(beat); prev += in_byte(&s); *d++ = (u8)prev; }
        if (vram && (n & 1)) { end[-1] = last; n--; }
        gba_out_done(g, dst, n, vram ? n >> 1 : n);
        GBA_CYC(g, size * 3);
        return true;
    }
    for (u32 i = 0; i < n; i += 2) {
        LONG_BEAT(beat);
        if (s.left < 2) s.p = gba_in_seg(g, s.a, &s.left);
        if (s.p && s.left >= 2) { prev += *(const u16a *)(const void *)s.p; s.p += 2; s.left -= 2; }
        else { prev += gba_read16(g, s.a); s.left = 0; }
        s.a += 2;
        *(u16a *)(void *)(dh + i) = (u16)prev;
    }
    gba_out_done(g, dst, n, n >> 1);
    GBA_CYC(g, size * 3);
    return true;
}
// Huffman: a table for the next 8 bits (value | bits << 8; 0: a longer code or a node outside the tree: bit by bit).
BIOS_COLD static bool huff_direct(gba_t *g, const u8 *tb, u32 tree, u32 tree_size, u32 data, u32 dst, u32 size, u32 bits)
{
    static u16 tab[256] BIOS_BSS;
    u32 words = (size + 3) >> 2, beat = 0;
    u8 *dh = (dst & 3) || size < 64 || (data >> 24) > 0x0B ? NULL : gba_out_span(g, dst, words * 4, true);
    if (!dh) return false;
    for (u32 i = 0; i < 256; ) {
        u32 at = 1, nv = tb[1], e = 0, n = 0, w = i << 24;
        while (n < 8) {
            u32 right = w >> 31, leaf = nv & (0x80u >> right);
            w <<= 1; n++;
            at = (at & ~1u) + ((nv & 0x3F) + 1) * 2 + right;
            if (at >= tree_size) { n = 8; break; }
            nv = tb[at];
            if (leaf) { e = nv | n << 8; break; }
        }
        for (u32 k = 256u >> n; k; k--) tab[i++] = (u16)e;
    }
    u32 w = 0, b = 0, nx = 0, out = 0, outbits = 0;                 // w: b bits left, from the top; nx: the word after it
    bool have = false;
    #define NEXTW() do { LONG_BEAT(beat); nx = gba_read32(g, data); data += 4; have = true; } while (0)
    for (u32 left = words; left; ) {
        if (b < 8 && !have) NEXTW();
        u32 e = tab[(b < 8 ? w | nx >> b : w) >> 24], n = e >> 8, nv;
        if (n) {
            nv = e & 0xFF;
            if (n <= b) { w <<= n; b -= n; }
            else { n -= b; w = nx << n; b = 32 - n; have = false; }
        } else {
            u32 at = 1, leaf;
            nv = tb[1];
            do {
                if (!b) { if (!have) NEXTW(); w = nx; b = 32; have = false; }
                u32 right = w >> 31;
                w <<= 1; b--;
                leaf = nv & (0x80u >> right);
                at = (at & ~1u) + ((nv & 0x3F) + 1) * 2 + right;
                nv = at < tree_size ? tb[at] : gba_read8(g, tree + at);
            } while (!leaf);
        }
        out |= nv << outbits;
        outbits += bits;
        if (outbits == 32) { *(u32a *)(void *)dh = out; dh += 4; left--; out = 0; outbits = 0; }
    }
    #undef NEXTW
    gba_out_done(g, dst, words * 4, words * 3);
    return true;
}

// Difference filters (GBATEK "BIOS Decompression Functions"): the first unit
// as it is, then each output = previous output + difference.
__attribute__((noinline)) static void diff_unfilter(gba_t *g, u32 src, u32 dst, int unit, bool vram)
{
    u32 size = gba_read32(g, src) >> 8;
    src += 4;
    out_t o = { g, dst, vram, 0, 0 };
    u32 prev = 0, beat = 0;
    for (u32 i = 0; i < size; i += (u32)unit) {
        LONG_BEAT(beat);
        if (unit == 1) {
            prev = (prev + gba_read8(g, src++)) & 0xFF;
            out_byte(&o, (u8)prev);
        } else {
            prev = (prev + gba_read16(g, src)) & 0xFFFF;
            gba_write16(g, dst + i, (u16)prev);
            src += 2;
        }
    }
    GBA_CYC(g, size * 3);
}

static void rle(gba_t *g, u32 src, u32 dst, bool vram)
{
    u32 hdr = gba_read32(g, src);
    u32 size = hdr >> 8, done = 0;
    src += 4;
    out_t o = { g, dst, vram, 0, 0 };
    u32 beat = 0;
    while (done < size) {
        LONG_BEAT(beat);
        u8 f = gba_read8(g, src++);
        if (f & 0x80) {
            u32 len = (f & 0x7F) + 3;
            u8 v = gba_read8(g, src++);
            for (u32 k = 0; k < len && done < size; k++, done++) out_byte(&o, v);
        } else {
            u32 len = (f & 0x7F) + 1;
            for (u32 k = 0; k < len && done < size; k++, done++) out_byte(&o, gba_read8(g, src++));
        }
    }
}

#ifdef __NDS__
__attribute__((naked, used, noinline, section(".text.gba_bios_init"))) static void rle_pad(void) { __asm__(".space 48"); }     // T243: rle is 48 bytes smaller: what follows stays
#endif
BIOS_COLD static void huff(gba_t *g, u32 src, u32 dst)
{
    u32 hdr = gba_read32(g, src);
    int bits = hdr & 15;
    if (bits != 1 && bits != 2 && bits != 4 && bits != 8) return;   // v123: other widths never end the loop
    u32 size = hdr >> 8;
    u32 tree = src + 4;
    u32 tree_size = (gba_read8(g, tree) + 1) * 2;
    u32 data = tree + tree_size;
    u32 out = 0, outbits = 0, written = 0;
    u32 node = tree + 1;
    u32 beat = 0;
    if ((src >> 24) - 8 <= 4 && !(src & 1) && size) {           // T162: data in ROM: the tree is read once (one node per bit went through the bus)
        static u8 tb[512];
        for (u32 i = 0; i < tree_size; i++) tb[i] = gba_read8(g, tree + i);
        if (huff_direct(g, tb, tree, tree_size, data, dst, size, (u32)bits)) return;
        #define TREE(o) ((o) < tree_size ? tb[o] : gba_read8(g, tree + (o)))
        u32 at = 1, nv = TREE(1);
        const u32 top = nv;
        while (written < size) {
            LONG_BEAT(beat);
            u32 word = gba_read32(g, data);
            data += 4;
            for (u32 b = 32; b && written < size; b--, word <<= 1) {
                u32 right = word >> 31, leaf = nv & (0x80u >> right);
                at = (at & ~1u) + ((nv & 0x3F) + 1) * 2 + right;
                nv = TREE(at);
                if (!leaf) continue;
                out |= nv << outbits;
                outbits += bits;
                at = 1; nv = top;
                if (outbits == 32) {
                    gba_write32(g, dst, out);
                    dst += 4; written += 4; out = 0; outbits = 0;
                }
            }
        }
        #undef TREE
        return;
    }
    while (written < size) {
        LONG_BEAT(beat);
        u32 word = gba_read32(g, data);
        data += 4;
        for (int b = 31; b >= 0 && written < size; b--) {
            u8 nv = gba_read8(g, node);
            u32 child = (node & ~1u) + ((nv & 0x3F) + 1) * 2;
            bool right = (word >> b) & 1;
            bool leaf = right ? (nv & 0x40) : (nv & 0x80);
            node = child + right;
            if (leaf) {
                out |= (u32)gba_read8(g, node) << outbits;
                outbits += bits;
                node = tree + 1;
                if (outbits == 32) {
                    gba_write32(g, dst, out);
                    dst += 4; written += 4; out = 0; outbits = 0;
                }
            }
        }
    }
}

static void bit_unpack(gba_t *g, u32 src, u32 dst, u32 info)
{
    u32 len = gba_read16(g, info);
    int sw = gba_read8(g, info + 2), dw = gba_read8(g, info + 3);
    if (!sw || sw > 8 || (sw & (sw - 1)) || !dw || dw > 32 || (dw & (dw - 1))) return;   // v123: invalid widths (sw 0: endless)
    u32 off = gba_read32(g, info + 4);
    bool zero_too = off >> 31;
    off &= 0x7FFFFFFF;
    u32 out = 0; int outbits = 0;
    for (u32 i = 0; i < len; i++) {
        u8 b = gba_read8(g, src + i);
        for (int k = 0; k < 8; k += sw) {
            u32 v = (b >> k) & ((1u << sw) - 1);
            if (v || zero_too) v += off;
            out |= v << outbits;
            outbits += dw;
            if (outbits >= 32) {
                gba_write32(g, dst, out);
                dst += 4; out = 0; outbits = 0;
            }
        }
    }
}

// Sine for the 256 BIOS angles (theta & 0xFF00), 1.14 fixed: quarter wave,
// 65 entries. Same values as lround(sin(x) * 16384) for every angle
// (checked), so no floating point and no libm.
static const s16 qsin[65] = { 0,402,804,1205,1606,2006,2404,2801,3196,3590,3981,4370,4756,5139,5520,5897,6270,6639,7005,7366,7723,8076,8423,8765,9102,9434,9760,10080,10394,10702,11003,11297,11585,11866,12140,12406,12665,12916,13160,13395,13623,13842,14053,14256,14449,14635,14811,14978,15137,15286,15426,15557,15679,15791,15893,15986,16069,16143,16207,16261,16305,16340,16364,16379,16384 };

static inline s16 sin256(u32 i)
{
    i &= 255;
    if (i <= 64) return qsin[i];
    if (i < 128) return qsin[128 - i];
    if (i <= 192) return (s16)-qsin[i - 128];
    return (s16)-qsin[256 - i];
}
static inline s16 fx_sin(u32 theta) { return sin256(theta >> 8); }
static inline s16 fx_cos(u32 theta) { return sin256((theta >> 8) + 64); }

// Integer square root: floor(sqrt(x)) for every 32-bit x.
static u32 isqrt32(u32 x)
{
    u32 r = 0, bit = 1u << 30;
    while (bit > x) bit >>= 2;
    while (bit) {
        if (x >= r + bit) { x -= r + bit; r = (r >> 1) + bit; }
        else r >>= 1;
        bit >>= 2;
    }
    return r;
}

// ArcTan as described for the BIOS (GBATEK): fixed-point polynomial in
// 32-bit ARM arithmetic (products wrap, shifts are arithmetic). In: tan in
// 1.14 (all 32 bits are used). Out: angle, 0x10000 = full turn (signed).
// The BIOS leaves the square term in r1 and the polynomial in r3.
static s32 mul32(s32 a, s32 b) { return (s32)((u32)a * (u32)b); }
static s32 bios_atan_r(s32 i, s32 *r1, s32 *r3)
{
    s32 a = -(mul32(i, i) >> 14);
    s32 b = (mul32(0xA9, a) >> 14) + 0x390;
    b = (mul32(b, a) >> 14) + 0x91C;
    b = (mul32(b, a) >> 14) + 0xFB6;
    b = (mul32(b, a) >> 14) + 0x16AA;
    b = (mul32(b, a) >> 14) + 0x2081;
    b = (mul32(b, a) >> 14) + 0x3651;
    b = (mul32(b, a) >> 14) + 0xA2F9;
    *r1 = a; *r3 = b;
    return mul32(i, b) >> 16;
}
static s32 atan_r1, atan_r3;             // registers the last bios_atan left
GBA_NWTAIL void *gba_atan_state(u32 i, u32 *n) { *n = 4; return i ? (void *)&atan_r3 : (void *)&atan_r1; }   // savestate (gba_state.c)
static s32 bios_atan(s32 i) { return bios_atan_r(i, &atan_r1, &atan_r3); }
static s32 div32(s32 n, s32 d) { return (n == (s32)0x80000000 && d == -1) ? n : n / d; }

// ArcTan2 (x, y) -> 0..0xFFFF, quadrant logic around bios_atan.
#define SHL14(v) ((s32)((u32)(v) << 14))
static u32 bios_atan2(s32 x, s32 y)
{
    if (y == 0) return x >= 0 ? 0 : 0x8000;
    if (x == 0) return y >= 0 ? 0x4000 : 0xC000;
    s32 r;
    if (y >= 0) {
        if (x >= 0) r = x >= y ? bios_atan(div32(SHL14(y), x)) : 0x4000 - bios_atan(div32(SHL14(x), y));
        else r = -x >= y ? 0x8000 + bios_atan(div32(SHL14(y), x)) : 0x4000 - bios_atan(div32(SHL14(x), y));
    } else {
        if (x <= 0) r = -x > -y ? 0x8000 + bios_atan(div32(SHL14(y), x)) : 0xC000 - bios_atan(div32(SHL14(x), y));
        else r = x >= -y ? 0x10000 + bios_atan(div32(SHL14(y), x)) : 0xC000 - bios_atan(div32(SHL14(x), y));
    }
    return (u32)r & 0xFFFF;
}

// 2^(k/12) for k = 0..12 in 16.16 (semitone steps of one octave).
static const u32 semi16[13] = { 65536, 69433, 73562, 77936, 82570, 87480, 92682,
                                98193, 104032, 110218, 116772, 123715, 131072 };

// ---------------------------------------------------------------- main ---
// T267: Stop: all clocks stand; the keypad (bit 12) or the Game Pak (13) end it (gba_frame_cb). Without them in IE: as Halt.
static void swi_stop(gba_t *g)
{
    u32 ie = IO16(g, 0x200);
    if ((ie & 0x3000) && !(IO16(g, 0x202) & ie & 0x3000)) {   // (an IRQ is waiting: no Stop)
        u32 on = 0;
        for (u32 n = 0; n < 4; n++) if (IO16(g, 0xBA + 12 * n) & 0x8000) { on |= 1u << n; IO16(g, 0xBA + 12 * n) &= 0x7FFF; }
        IO16(g, 0x306) = (u16)on;                           // no DMA either (Dr. Mario: HBlank DMA into the display registers)
        IO16(g, 0x302) = (u16)ie; IO16(g, 0x200) = ie & 0x3000; g->epoch++;
    }
    g->halted = true;
}
// T316: the BIOS sound driver. Interface: GBATEK. The mixing is our own. All state is in the game's work area (so it is in a savestate too).
// Header (+04h-+13h are "user access prohibited", used here as below), channels at +50h (40h each), buffers at +350h (right) and +980h (left).
#ifdef __NDS__
#define SND_FN __attribute__((section(".twl.text"), noinline, long_call, target("arm"), optimize("O2")))
#define SND_RO __attribute__((section(".twl.rodata")))
#else
#define SND_FN __attribute__((noinline))
#define SND_RO
#endif
#define SA_PTR   0x03007FF0u            // GBATEK: the BIOS keeps the address of the work area here
#define SA_ID    0x4F444E53u            // ours: a work area made by snd_init (a game's own library has another word: not touched)
#define SA_CNT   0x04u                  // u8 periods until the DMAs start again; u8 +5 reverb
#define SA_CH    0x06u                  // u8 channels, u8 +7 master volume (0-15)
#define SA_SPF   0x08u                  // u16 samples per picture, u16 +0Ah periods in the buffer
#define SA_VCH   0x50u
#define SA_PCM   0x350u
#define SA_BUF   0x630u
#define SA_END   0xFB0u
SND_RO static const u16 snd_spf[12] = { 96, 132, 176, 224, 264, 304, 352, 448, 528, 608, 672, 704 };     // 5734 ... 42048 Hz: 280896 cycles / these = whole cycles
SND_FN static void snd_dma(gba_t *g, u32 sa, bool on)
{
    for (u32 k = 0; k < 2; k++) {
        u32 r = 0x040000BC + 12 * k;
        gba_write16(g, r + 10, 0);
        if (!on) continue;
        gba_write32(g, r, sa + SA_PCM + k * SA_BUF);
        gba_write32(g, r + 4, 0x040000A0 + 4 * k);
        gba_write16(g, r + 8, 4);
        gba_write16(g, r + 10, 0xB600);                       // sound FIFO, 32 bit, repeat
    }
}
SND_FN static void snd_zero(gba_t *g, u32 a, u32 n) { for (u32 i = 0; i < n; i += 4) gba_write32(g, a + i, 0); }
SND_FN static void snd_rate(gba_t *g, u32 sa, u32 k)          // k 1-12
{
    u32 n = snd_spf[k - 1];
    gba_write16(g, 0x04000102, 0);
    snd_dma(g, sa, false);
    snd_zero(g, sa + SA_PCM, 2 * SA_BUF);
    gba_write16(g, sa + SA_SPF, (u16)n);
    gba_write16(g, sa + SA_SPF + 2, (u16)(SA_BUF / n));
    gba_write8(g, sa + SA_CNT, (u8)(SA_BUF / n));
    snd_dma(g, sa, true);
    gba_write16(g, 0x04000100, (u16)(0x10000 - 280896 / n));
    gba_write16(g, 0x04000102, 0x80);
}
SND_FN static void snd_mode(gba_t *g, u32 sa, u32 m)
{
    if (m & 0x80) gba_write8(g, sa + SA_CNT + 1, (u8)(m & 0x7F));
    u32 c = m >> 8 & 15, v = m >> 12 & 15, f = m >> 16 & 15, b = m >> 20 & 15;
    if (c) {
        gba_write8(g, sa + SA_CH, (u8)(c > 12 ? 12 : c));
        for (u32 i = 0; i < 12; i++) gba_write8(g, sa + SA_VCH + 0x40 * i, 0);
    }
    if (v) gba_write8(g, sa + SA_CH + 1, (u8)v);
    if (b >= 8 && b <= 11) gba_write16(g, 0x04000088, (u16)((gba_read16(g, 0x04000088) & 0x3FFF) | (b - 8) << 14));
    if (f >= 1 && f <= 12) snd_rate(g, sa, f);
}
// One call per picture: the envelopes, then the next period of the buffer (the one after the period that plays now).
SND_FN static void snd_main(gba_t *g, u32 sa)
{
    u32 spf = gba_read16(g, sa + SA_SPF), np = gba_read16(g, sa + SA_SPF + 2), cnt = gba_read8(g, sa + SA_CNT);
    if (spf < 96 || spf > 704 || !np || np > 16) return;
    u32 at = np - (cnt > np ? np : cnt) + 1, out = sa + SA_PCM + (at >= np ? 0 : at * spf);
    u32 rev = gba_read8(g, sa + SA_CNT + 1) & 0x7F, nc = gba_read8(g, sa + SA_CH), mv = (gba_read8(g, sa + SA_CH + 1) & 15) + 1, per = 280896 / spf, live = 0;
    struct { u32 c, data, pos, frac, step, size, loop, cw, w; s32 vr, vl; } ch[12];
    if (nc > 12) nc = 12;
    for (u32 i = 0; i < nc; i++) {
        u32 c = sa + SA_VCH + 0x40 * i, h = gba_read32(g, c), sf = h & 0xFF, ad = gba_read32(g, c + 4), env = gba_read8(g, c + 9);
        if (!(sf & 0xC7)) continue;
        u32 wp = gba_read32(g, c + 0x24), size = 0, stat = 0;
        if (wp >= 0x02000000 && wp < 0x0E000000) { stat = gba_read16(g, wp + 2); size = gba_read32(g, wp + 12); }
        if (!size || size > 0x02000000 || (sf & 0xC0) == 0xC0) { gba_write8(g, c, 0); continue; }    // nothing to play, or stopped before it began
        if (sf & 0x80) { env = 0; sf = 3; gba_write32(g, c + 0x18, 0); gba_write32(g, c + 0x1C, 0); }
        if (sf & 0x40) { env = env * (ad >> 24) >> 8; if (!env) sf = 0; }
        else if ((sf & 3) == 3) { env += ad & 0xFF; if (env >= 255) { env = 255; sf = 2; } }
        else if ((sf & 3) == 2) { u32 su = ad >> 16 & 0xFF; env = env * (ad >> 8 & 0xFF) >> 8; if (env <= su) { env = su; sf = 1; } if (!env) sf = 0; }
        gba_write8(g, c, (u8)sf); gba_write8(g, c + 9, (u8)env);
        if (!sf) continue;
        ch[live].c = c; ch[live].data = wp + 16; ch[live].size = size;
        ch[live].loop = gba_read32(g, wp + 8); if (!(stat & 0x4000) || ch[live].loop >= size) ch[live].loop = ~0u;
        ch[live].pos = gba_read32(g, c + 0x18); ch[live].frac = gba_read32(g, c + 0x1C) & 0xFFFF;
        // step 16.16 = fr / (2^24 / per). Bit 3 of byte 1: one sample per output sample (Rampage: fr is not a frequency there)
        ch[live].step = h & 0x800 ? 0x10000 : (u32)((unsigned long long)gba_read32(g, c + 0x20) * per >> 8);
        ch[live].vr = (s32)((h >> 16 & 0xFF) * env * mv >> 12); ch[live].vl = (s32)((h >> 24) * env * mv >> 12);
        ch[live].cw = ~0u; ch[live].w = 0;
        live++;
    }
    for (u32 o = 0; o < spf; o += 4) {
        s32 r[4] = { 0, 0, 0, 0 }, l[4] = { 0, 0, 0, 0 };
        if (rev) {                                            // what is still in the buffer from the last round comes back, on both sides
            u32 a = gba_read32(g, out + o), b = gba_read32(g, out + SA_BUF + o);
            for (u32 k = 0; k < 4; k++) l[k] = r[k] = ((s32)(s8)(a >> 8 * k) + (s8)(b >> 8 * k)) * (s32)rev;
        }
        for (u32 i = 0; i < live; i++) {
            if (!ch[i].data) continue;
            u32 pos = ch[i].pos, fr = ch[i].frac;
            for (u32 k = 0; k < 4; k++) {
                if (pos >= ch[i].size) {
                    if (ch[i].loop == ~0u) { gba_write8(g, ch[i].c, 0); ch[i].data = 0; break; }
                    pos = ch[i].loop + (pos - ch[i].size) % (ch[i].size - ch[i].loop);
                }
                u32 a = ch[i].data + pos;
                if ((a & ~3u) != ch[i].cw) { ch[i].cw = a & ~3u; ch[i].w = gba_read32(g, a & ~3u); }
                s32 x = (s8)(ch[i].w >> 8 * (a & 3));
                if (fr) {
                    a++;
                    if ((a & ~3u) != ch[i].cw) { ch[i].cw = a & ~3u; ch[i].w = gba_read32(g, a & ~3u); }
                    x = x * 256 + (((s8)(ch[i].w >> 8 * (a & 3)) - x) * (s32)(fr >> 8));
                } else x *= 256;
                r[k] += x * ch[i].vr >> 8; l[k] += x * ch[i].vl >> 8;
                fr += ch[i].step & 0xFFFF; pos += (ch[i].step >> 16) + (fr >> 16); fr &= 0xFFFF;
            }
            ch[i].pos = pos; ch[i].frac = fr;
        }
        u32 a = 0, b = 0;
        for (u32 k = 0; k < 4; k++) {
            s32 x = r[k] >> 8, y = l[k] >> 8;
            x = x > 127 ? 127 : x < -128 ? -128 : x; y = y > 127 ? 127 : y < -128 ? -128 : y;
            a |= (u32)(x & 0xFF) << 8 * k; b |= (u32)(y & 0xFF) << 8 * k;
        }
        gba_write32(g, out + o, a); gba_write32(g, out + SA_BUF + o, b);
    }
    for (u32 i = 0; i < live; i++) if (ch[i].data) { gba_write32(g, ch[i].c + 0x18, ch[i].pos); gba_write32(g, ch[i].c + 0x1C, ch[i].frac); }
}
// The time of these calls is not counted (as before: the calls did nothing). A real console needs time for the mixing, but an interrupt can come in
// between there; here the call is one step, and a long one would hold back the game's HBlank interrupts.
SND_FN static void snd_swi(gba_t *g, u32 n)
{
    u32 sa = n == 0x1A ? g->r[0] : gba_read32(g, SA_PTR);
    if ((sa & 3) || ((sa >> 24) != 2 && (sa >> 24) != 3) || (n != 0x1A && gba_read32(g, sa) != SA_ID)) return;
    switch (n) {
    case 0x1A:                                                // SoundDriverInit
        snd_zero(g, sa, SA_PCM);
        gba_write32(g, SA_PTR, sa);
        gba_write32(g, sa, SA_ID);
        gba_write16(g, 0x04000084, 0x80);
        gba_write16(g, 0x04000082, (u16)((gba_read16(g, 0x04000082) & 3) | 0xA90C));    // A: right, B: left, full volume, timer 0, both FIFOs empty
        snd_mode(g, sa, 0x94F800);                            // 8 channels, volume 15, 13379 Hz, 8 bits
        break;
    case 0x1B: snd_mode(g, sa, g->r[0]); break;               // SoundDriverMode
    case 0x1C: snd_main(g, sa); break;                        // SoundDriverMain
    case 0x1D: {                                              // SoundDriverVSync
        u32 c = gba_read8(g, sa + SA_CNT);
        if (!c) break;                                        // stopped (28h)
        if (!--c) { c = gba_read16(g, sa + SA_SPF + 2); snd_dma(g, sa, true); }
        gba_write8(g, sa + SA_CNT, (u8)c);
        break;
    }
    case 0x1E:                                                // SoundChannelClear
        for (u32 i = 0; i < 12; i++) gba_write8(g, sa + SA_VCH + 0x40 * i, 0);
        snd_zero(g, sa + SA_PCM, 2 * SA_BUF);
        break;
    case 0x28:                                                // SoundDriverVSyncOff
        snd_dma(g, sa, false);
        gba_write8(g, sa + SA_CNT, 0);
        snd_zero(g, sa + SA_PCM, 2 * SA_BUF);
        break;
    case 0x29: gba_write8(g, sa + SA_CNT, 1); break;          // SoundDriverVSyncOn: the next 1Dh starts the DMAs
    }
}
bool gba_hle_swi(gba_t *g, u32 n)
{
    u32 *r = g->r;
    // T143: decompression calls (0x10-0x18) with a source in the BIOS area do nothing. GBATEK says this for CpuSet /
    // CpuFastSet only; here it is INFERRED: Yoshi's Island (SMA3) calls LZ77 with source 0 at a level start (Froggers too).
    // The size is then the BIOS open-bus value: 14.9 MB of output, all of EWRAM lost, 15-20 s per call on the DSi with the
    // sound in a loop. The game runs on real hardware, so the real BIOS cannot do that. (8 cycles: as cpu_set.)
    if (n - 0x10 <= 8 && !(r[0] & 0x0E000000)) { GBA_CYC(g, 8); return true; }
    switch (n) {
    case 0x00: {                                            // SoftReset
        u8 ram = g->iwram[0x7FFA];                          // return flag, read before the clear
        memset(g->iwram + 0x7E00, 0, 0x200);
        gba_rmark_host(g->ewram, g->iwram + 0x7E00, 0x200);
        gba_soft_reset(g, ram ? 0x02000000 : 0x08000000);
        return true;
    }
    case 0x01: {                                            // RegisterRamReset
        u32 f = r[0];
        if (f & 0x01) { memset(g->ewram, 0, GBA_EWRAM_SIZE); gba_rmark_host(g->ewram, g->ewram, GBA_EWRAM_SIZE); }
        if (f & 0x02) { memset(g->iwram, 0, GBA_IWRAM_SIZE - 0x200); gba_rmark_host(g->ewram, g->iwram, GBA_IWRAM_SIZE - 0x200); }
        if (f & 0x04) memset(g->pal, 0, sizeof(g->pal));
        if (f & 0x08) { memset(g->vram, 0, GBA_VRAM_SIZE); g->vram_dirty[0] = g->vram_dirty[1] = g->vram_dirty[2] = ~0u; }
        if (f & 0x10) memset(g->oam, 0, sizeof(g->oam));
        // GBATEK: the call always sets DISPCNT=0080h (forced blank). Bits 5-7
        // reset the SIO, sound and all other I/O registers (Double Dragon
        // Advance: IE and the DMA1 sound IRQ from the intro must not stay on).
        gba_write16(g, 0x04000000, 0x0080);
        if (f & 0x20) {
            for (u32 o = 0x120; o < 0x12C; o += 2) gba_write16(g, 0x04000000 + o, 0);
            gba_write16(g, 0x04000134, 0x8000);             // RCNT: general purpose mode
        }
        if (f & 0x40) {
            for (u32 o = 0x60; o < 0x84; o += 2) gba_write16(g, 0x04000000 + o, 0);
            gba_write16(g, 0x04000084, 0);                  // master off
        }
        if (f & 0x80) {
            for (u32 o = 0x02; o < 0x58; o += 2)
                gba_write16(g, 0x04000000 + o, (o == 0x20 || o == 0x26 || o == 0x30 || o == 0x36) ? 0x100 : 0);
            for (u32 o = 0xB0; o < 0xE0; o += 2) gba_write16(g, 0x04000000 + o, 0);
            for (u32 o = 0x100; o < 0x110; o += 2) gba_write16(g, 0x04000000 + o, 0);
            gba_write16(g, 0x04000132, 0);                  // KEYCNT
            gba_write16(g, 0x04000200, 0);                  // IE
            gba_write16(g, 0x04000202, 0xFFFF);             // IF: acknowledge all
            gba_write16(g, 0x04000204, 0);                  // WAITCNT
            gba_write16(g, 0x04000208, 0);                  // IME
        }
        return true;
    }
    case 0x02:                                              // Halt
        g->halted = true;
        return true;
    case 0x03: swi_stop(g); return true;
    case 0x04: case 0x05: {                                 // IntrWait, VBlankIntrWait
        if (n == 0x05) { r[0] = 1; r[1] = 1; }
        u16 flags = r[1] & 0x3FFF;
        if (!g->intrwait_active) {
            g->intrwait_active = true;
            IO16(g, 0x208) = 1;                             // BIOS sets IME
            if (r[0]) { BIOS_IF(g) &= ~flags; gba_rmark(0x03007FF8); }
            g->halted = true;
            return true;
        }
        if (BIOS_IF(g) & flags) {
            BIOS_IF(g) &= ~flags; gba_rmark(0x03007FF8);
            g->intrwait_active = false;
            return true;
        }
        g->halted = true;
        return true;
    }
    case 0x06: case 0x07: {                                 // Div, DivArm
        s32 num = (s32)(n == 6 ? r[0] : r[1]), den = (s32)(n == 6 ? r[1] : r[0]);
        if (den == 0) { r[0] = num < 0 ? (u32)-1 : 1; r[1] = (u32)num; r[3] = 1; return true; }
        s32 q = div32(num, den), m = (s32)((u32)num - (u32)q * (u32)den);      // T211: was num % den: a second (software) division
        r[0] = (u32)q; r[1] = (u32)m; r[3] = q < 0 ? 0u - (u32)q : (u32)q;
        // r2 stays: the BIOS saves it (T266; the mGBA suite only had the opcode in r2 before the call)
        GBA_CYC(g, 40);
        return true;
    }
    case 0x08:                                              // Sqrt
        r[0] = isqrt32(r[0]);
        return true;
    case 0x09: {                                            // ArcTan (1.14 in, 0..0xFFFF out)
        r[0] = (u32)bios_atan((s32)r[0]);
        r[1] = (u32)atan_r1; r[3] = (u32)atan_r3;
        return true;
    }
    case 0x0A: {                                            // ArcTan2
        s32 x = (s32)r[0], y = (s32)r[1];
        atan_r1 = y;                                        // r1 unchanged unless ArcTan runs
        r[0] = bios_atan2(x, y);
        r[1] = (u32)atan_r1; r[3] = 0x170;
        return true;
    }
    case 0x0B: cpu_set(g, r[0], r[1], r[2], false); return true;
    case 0x0C: cpu_set(g, r[0], r[1], r[2], true); return true;
    case 0x0D: r[0] = 0xBAAE187F; return true;              // GetBiosChecksum
    case 0x0E: {                                            // BgAffineSet
        u32 s = r[0], d = r[1];
        for (u32 i = 0; i < r[2]; i++, s += 20, d += 16) {
            s32 ox = (s32)gba_read32(g, s), oy = (s32)gba_read32(g, s + 4);
            s16 dx = (s16)gba_read16(g, s + 8), dy = (s16)gba_read16(g, s + 10);
            s16 sx = (s16)gba_read16(g, s + 12), sy = (s16)gba_read16(g, s + 14);
            u16 th = gba_read16(g, s + 16) & 0xFF00;
            s32 c = fx_cos(th), sn = fx_sin(th);
            s16 pa = (s16)((sx * c) >> 14), pb = (s16)(-(sx * sn) >> 14);
            s16 pc = (s16)((sy * sn) >> 14), pd = (s16)((sy * c) >> 14);
            gba_write16(g, d, pa); gba_write16(g, d + 2, pb);
            gba_write16(g, d + 4, pc); gba_write16(g, d + 6, pd);
            gba_write32(g, d + 8, (u32)(ox - (pa * dx + pb * dy)));
            gba_write32(g, d + 12, (u32)(oy - (pc * dx + pd * dy)));
        }
        return true;
    }
    case 0x0F: {                                            // ObjAffineSet
        u32 s = r[0], d = r[1], stride = r[3];
        for (u32 i = 0; i < r[2]; i++, s += 8) {
            s16 sx = (s16)gba_read16(g, s), sy = (s16)gba_read16(g, s + 2);
            u16 th = gba_read16(g, s + 4) & 0xFF00;
            s32 c = fx_cos(th), sn = fx_sin(th);
            gba_write16(g, d, (u16)((sx * c) >> 14)); d += stride;
            gba_write16(g, d, (u16)(-(sx * sn) >> 14)); d += stride;
            gba_write16(g, d, (u16)((sy * sn) >> 14)); d += stride;
            gba_write16(g, d, (u16)((sy * c) >> 14)); d += stride;
        }
        return true;
    }
    case 0x10: bit_unpack(g, r[0], r[1], r[2]); return true;
    case 0x11: lz77(g, r[0], r[1], false); return true;
    case 0x12: lz77(g, r[0], r[1], true); return true;
    case 0x13: huff(g, r[0], r[1]); return true;
    case 0x14: case 0x15: if (!rle_fast(g, r[0], r[1], n & 1)) rle(g, r[0], r[1], n & 1); return true;
    case 0x16: case 0x17: case 0x18: if (!diff_direct(g, r[0], r[1], n == 0x18 ? 2 : 1, n == 0x17)) diff_unfilter(g, r[0], r[1], n == 0x18 ? 2 : 1, n == 0x17); return true;
    case 0x27: if (r[2] & 0x80) swi_stop(g); else g->halted = true; return true;   // CustomHalt (Halt or Stop)
    case 0x1A: case 0x1B: case 0x1C: case 0x1D: case 0x1E:    // BIOS sound driver (T316)
    case 0x28: case 0x29: snd_swi(g, n); return true;
    case 0x20: case 0x21: case 0x22: case 0x23: case 0x24:    // not implemented (not documented): these only
    case 0x2A:                                                // make sound: the game goes on.
        return true;
    case 0x19: return true;                                 // SoundBias: no audio yet
    case 0x1F: {                                            // MidiKey2Freq
        // freq / 2^((180 - key - fp/256) / 12), integer: octaves + semitone
        // table with linear steps of 1/256 semitone.
        u32 freq = gba_read32(g, r[0] + 4);
        s32 p = 180 * 256 - (s32)r[1] * 256 - (s32)(r[2] & 0xFF);   // 1/256 semitones
        if (p < 0) p = 0;
        u32 oct = (u32)p / 3072, rem = (u32)p % 3072, k = rem >> 8, f = rem & 255;
        u32 m = semi16[k] + (((semi16[k + 1] - semi16[k]) * f) >> 8);   // 2^(rem/3072), 16.16
        r[0] = oct >= 32 ? 0 : (u32)((((u64)freq << 16) / m) >> oct);
        return true;
    }
    default:
        return false;
    }
}
