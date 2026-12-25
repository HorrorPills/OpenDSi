// T118: included once by gba_video.c, before ln_build_old
#ifndef LN_ROWS_ATTR
#define LN_ROWS_ATTR static inline __attribute__((always_inline))
#endif
// T221: one pass over the log, e[n] = a sentinel (line 255), t32 = (u32 *)(cur + 0x30). got[0] / got[1]: the registers that it writes (as ln_mask).
// Reference points only for a BG whose columns are in the table; the backdrop column only when it is used (bd).
// Also the BGxCNT columns (& 0xFFCF as stage_tiles: GBA bits 4-5 unused, DS char base high) and the list of DISPCNT changes for ln_runs (were passes of
// their own: ln_ctl_pre, ln_ctl_rows). got[2]: DISPCNT bits 7-12 or 0-2 change (group D).
// The mask of a line is mirrored (register i: bit (32 - i) & 31): ROR takes the shift modulo 32, so the line bit in x >> 17 does no harm.
#define LN_M(i) (1u << ((32 - (i)) & 31))
typedef u32 __attribute__((may_alias)) lnu32a;            // the template is written as u16, read as u32
typedef struct { s32 x, y, pb, pd; } lnref_t;
#define LN_REF(b, i0) do { lnref_t *q = &rf[b]; const u16 *c = cur + (i0); s32 vx, vy; \
        if (m & (LN_M((i0) + 4) | LN_M((i0) + 5))) vx = sx28(c[4], c[5]); else vx = q->x + q->pb;      /* T154: X and Y restart alone */ \
        if (m & (LN_M((i0) + 6) | LN_M((i0) + 7))) vy = sx28(c[6], c[7]); else vy = q->y + q->pd; \
        q->x = vx; q->y = vy; q->pb = (s16)c[1]; q->pd = (s16)c[3]; \
        ((lnu32a *)t32)[((i0) + 4) >> 1] = (u32)(vx - DX * (s16)c[0]); ((lnu32a *)t32)[((i0) + 6) >> 1] = (u32)(vy - DX * (s16)c[2]); } while (0)
LN_ROWS_ATTR void ln_rows_tmpl(u32 *const t32, u16 *cur, u32 *e, u32 n, u32 mode, bool win, const u32 *lo, const u32 *w, u32 *ta, u32 *tb, u16 *tc, bool bd, u32 *got)
{
    u16 *t = (u16 *)t32;
    for (u32 o = 0x10; o < 0x58; o += 2) t[o >> 1] = ln_conv(o, cur, mode, win);
    for (u32 i = 4; i < 8; i++) t[i] = cur[i] & 0xFFCF;
    u32 nd = 0, last = cur[0];
    u32 ea = lo[0] + 4 * w[0];
    bool use2 = w[0] && lo[0] < 0x30 && ea > 0x28, use3 = w[0] && lo[0] < 0x40 && ea > 0x38;
    lnref_t rf[2];
    for (int b = 0; b < 2; b++) {
        u32 o = b ? 0x30 : 0x20;
        rf[b].x = sx28(cur[(o + 8) >> 1], cur[(o + 10) >> 1]);
        rf[b].y = sx28(cur[(o + 12) >> 1], cur[(o + 14) >> 1]);
        rf[b].pb = rf[b].pd = 0;                              // line 0: the start value itself
    }
    const lnu32a *sa = (const lnu32a *)t32 + (lo[0] >> 2), *sbb = (const lnu32a *)t32 + (lo[1] >> 2);
    u32 *const end = e + n;
    *end = 0xFF000000;
    u32 ma = 0, mb = 0;
    const u32 w0 = w[0], w1 = w[1];
    u32 *da = ta + DY * w0, *db = tb + DY * w1;
    tc += DY;
    for (u32 y = 0; y < 160; y++) {                           // the entries of the lines before y
        u32 m = 0, x;
        for (;;) {
#ifdef __NDS__
            u32 q, i2;
            __asm__ volatile(
                "1: ldr %[x], [%[e]], #4\n"
                "   and %[i], %[fe], %[x], lsr #16\n"
                "   cmp %[y], %[x], lsr #24\n"
                "   bls 2f\n"
                "   strh %[x], [%[i], %[c]]!\n"
                "   mov %[q], %[x], lsr #17\n"
                "   tst %[x], #0x400000\n"
                "   strh %[x], [%[i], #0x60]\n"
                "   orreq %[m], %[m], %[one], ror %[q]\n"
                "   beq 1b\n"
                "2:\n"
                : [x] "=&r"(x), [e] "+&r"(e), [i] "=&r"(i2), [q] "=&r"(q), [m] "+&r"(m)
                : [fe] "r"(0xFE), [y] "r"(y), [c] "r"(cur), [one] "r"(1) : "cc", "memory");
            if ((x >> 24) >= y) { e--; break; }
            u32 i = x >> 17 & 0x7F;                           // from 0x40 on: its value needs ln_conv
#else
            x = *e;
            if ((x >> 24) >= y) break;
            e++;
            u32 i = x >> 17 & 0x7F;
            cur[i] = t[i] = (u16)x;
            if (!(x & 0x400000)) { m |= LN_M(i); continue; }
#endif
            mb |= 1u << (i & 31);
            if (i < 0x2C) t[i] = ln_conv(2 * i, cur, mode, win);
        }
        ma |= m;
        if (m & (LN_M(0) | LN_M(4) | LN_M(5) | LN_M(6) | LN_M(7))) {
            for (u32 i = 4; i < 8; i++) t[i] = cur[i] & 0xFFCF;
            if ((cur[0] ^ last) & 0x1F87) {
                last = cur[0];
                if (nd < LN_DC) ln_dc[nd] = (y - 1) << 24 | last;
                nd++;                                         // > LN_DC: ln_runs scans the log
            }
        }
        for (u32 q = m & 0x01FE0000; q; q &= q - 1) {         // text scroll, registers 8-15
            u32 i = 32 - (u32)__builtin_ctz(q);
            t[i] = (u16)((cur[i] - (i & 1 ? DY : DX)) & 0x1FF);
        }
        if (use2) LN_REF(0, 0x10);                            // reference points: DS line start = GBA pixel -DX
        if (use3) LN_REF(1, 0x18);
        if (bd) tc[y] = cur[0x2C];
        for (u32 i = 0; i < w0; i++) *da++ = sa[i];
        for (u32 i = 0; i < w1; i++) *db++ = sbb[i];
    }
    u32 a = 0;
    for (; ma; ma &= ma - 1) a |= 1u << ((32 - (u32)__builtin_ctz(ma)) & 31);
    for (; e != end; e++) { u32 i = *e >> 17; if (i & 0x20) mb |= 1u << (i & 31); else a |= 1u << (i & 31); }   // behind line 159: no row, but they count for the range
    got[0] = a; got[1] = mb; got[2] = nd;
    ln_dn = nd;
}
