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
static void out_byte(out_t *o, u8 b)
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

// T160: LZ77 straight into the target memory (lz77 below went through the bus for every byte). Same bytes, marks, write count and
// scratch window as lz77. false: nothing changed (target not in one plain piece, or the source can lie in the target).
static bool lz77_direct(gba_t *g, u32 src, u32 dst, u32 size, bool vram)
{
    u8 *const dh = gba_out_span(g, dst, size, vram), *win = g->scratch;
    if (!dh || !size) return false;
    u32 sr = src >> 24, left = 0, beat = 0;
    if (sr != 2 && sr != 3 && (sr < 8 || sr > 0xC)) return false;
    if (sr < 4) {
        u32 most = size + (size >> 3) + 32;                     // a stream is at most 9/8 of its output
        const u8 *s = gba_in_seg(g, src, &left);
        if (most > left || (s < dh + size && dh < s + most)) return false;
        left = 0;
    }
    u8 *d = dh, *const end = dh + size, last = end[-1];
    const u8 *sp = NULL;
    while (d < end) {
        LONG_BEAT(beat);
        u8 tmp[17];
        const u8 *p;
        if (left < 17) sp = gba_in_seg(g, src, &left);
        bool edge = left < 17;                                  // one group (at most 17 bytes) can cross the end of the piece
        if (edge) {
            u32 f = tmp[0] = gba_read8(g, src), n = 8;
            for (; f; f &= f - 1) n++;
            for (u32 i = 1; i <= n; i++) tmp[i] = gba_read8(g, src + i);
            p = tmp;
        } else p = sp;
        const u8 *const p0 = p;
        u32 flags = (u32)*p++ << 24;
        if (!flags && end - d >= 8) {
            d[0] = p[0]; d[1] = p[1]; d[2] = p[2]; d[3] = p[3]; d[4] = p[4]; d[5] = p[5]; d[6] = p[6]; d[7] = p[7];
            d += 8; p += 8;
        } else for (int i = 0; i < 8 && d < end; i++, flags <<= 1) {
            if (!(flags & 0x80000000u)) { *d++ = *p++; continue; }
            u32 b1 = p[0], len = (b1 >> 4) + 3, disp = (((b1 & 15) << 8) | p[1]) + 1;
            p += 2;
            if (len > (u32)(end - d)) len = (u32)(end - d);
            while (len && disp > (u32)(d - dh)) { *d = win[((u32)(d - dh) - disp) & 0xFFF]; d++; len--; }     // before the start: the old window
            const u8 *q = d - disp;
            for (; len; len--) *d++ = *q++;
        }
        u32 used = (u32)(p - p0);
        src += used;
        if (edge) left = 0;
        else { sp += used; left -= used; }
    }
    for (u32 o = size > 4096 ? size - 4096 : 0; o < size; ) {       // the window as lz77 leaves it
        u32 w = o & 0xFFF, n = 4096 - w < size - o ? 4096 - w : size - o;
        memcpy(win + w, dh + o, n);
        o += n;
    }
    if (vram && (size & 1)) { end[-1] = last; size--; }             // 16-bit writes: an odd last byte is never written
    gba_out_done(g, dst, size, vram ? size >> 1 : size);
    return true;
}

static void lz77(gba_t *g, u32 src, u32 dst, bool vram)
{
    u32 beat = 0;
    u32 hdr = gba_read32(g, src);
    u32 size = hdr >> 8, done = 0;
    src += 4;
    out_t o = { g, dst, vram, 0, 0 };
    // Keep a copy of output for back-references (VRAM writes are 16-bit).
    // GBA LZ77: displacement <= 4096, so a 4 KB ring is enough (was 256 KB
    // of static memory); it lives in the shared GBA scratch buffer.
    if (lz77_direct(g, src, dst, size, vram)) { GBA_CYC(g, size * 3); return; }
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
static bool in_plain(gba_t *g, u32 src, u32 most, const u8 *dh, u32 size)
{
    u32 r = src >> 24, left;
    if (r - 8 <= 4) return true;
    if (r != 2 && r != 3) return false;
    const u8 *s = gba_in_seg(g, src, &left);
    return most <= left && !(s < dh + size && dh < s + most);
}
BIOS_COLD static bool rle_direct(gba_t *g, u32 src, u32 dst, bool vram)
{
    u32 size = gba_read32(g, src) >> 8;
    src += 4;
    u8 *const dh = gba_out_span(g, dst, size, vram);
    if (!dh || !size || !in_plain(g, src, 2 * size + 2, dh, size)) return false;
    in_t s = { g, NULL, 0, src };
    u8 *d = dh, *const end = dh + size, last = end[-1];
    u32 beat = 0;
    while (d < end) {
        LONG_BEAT(beat);
        u32 f = in_byte(&s), len = (f & 0x7F) + 1;
        if (f & 0x80) {
            u8 v = in_byte(&s);
            len += 2;
            if (len > (u32)(end - d)) len = (u32)(end - d);
            for (; len; len--) *d++ = v;
        } else {
            if (len > (u32)(end - d)) len = (u32)(end - d);
            for (; len; len--) *d++ = in_byte(&s);
        }
    }
    if (vram && (size & 1)) { end[-1] = last; size--; }             // 16-bit writes: an odd last byte is never written
    gba_out_done(g, dst, size, vram ? size >> 1 : size);
    return true;
}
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
    case 0x14: case 0x15: if (!rle_direct(g, r[0], r[1], n & 1)) rle(g, r[0], r[1], n & 1); return true;
    case 0x16: case 0x17: case 0x18: if (!diff_direct(g, r[0], r[1], n == 0x18 ? 2 : 1, n == 0x17)) diff_unfilter(g, r[0], r[1], n == 0x18 ? 2 : 1, n == 0x17); return true;
    case 0x27: if (r[2] & 0x80) swi_stop(g); else g->halted = true; return true;   // CustomHalt (Halt or Stop)
    case 0x1A: case 0x1B: case 0x1C: case 0x1D: case 0x1E:    // BIOS sound driver: not
    case 0x20: case 0x21: case 0x22: case 0x23: case 0x24:    // implemented. These only
    case 0x28: case 0x29: case 0x2A:                          // make sound: the game goes on.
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
