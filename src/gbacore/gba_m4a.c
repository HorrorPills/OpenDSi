// OpenDSi GBA core: the sound mixer loop of Nintendo's standard GBA sound
// engine (MP2K, "m4a"), run natively. Games copy it to IWRAM; it is the
// pitched, interpolating inner loop of the channel mixer and in the tested
// games it is about 70 % of all executed instructions. Same registers, flags,
// memory writes and cycle counts as the interpreter, checked by comparing
// state hashes (src/tools/gbaprobe, M4A=1). Identified by a checksum of its
// 27 instruction words; any other code runs as usual.
//
// The loop (ARM, from its outer head O; L = O + 8 is the per-sample head):
//   O  ldr r6,[r5]                 right output word
//      ldr r7,[r5,#0x630]          left output word
//   L  mul lr,r9,r1 ; add lr,r0,lr,asr #23           interpolated sample
//      mul ip,sl,lr ; bic ip,#0xFF0000 ; add r6,ip,r6,ror #8
//      mul ip,fp,lr ; bic ip,#0xFF0000 ; add r7,ip,r7,ror #8
//      add r9,r9,r4 ; lsrs lr,r9,#23 ; beq N          position step
//      bic r9,#0x3F800000 ; subs r2,r2,lr ; ble END   sample end: leave
//      subs lr,lr,#1 ; addeq r0,r0,r1 ; ldrsbne r0,[r3,lr]!
//      ldrsb r1,[r3,#1]! ; sub r1,r1,r0
//   N  adds r5,r5,#0x40000000 ; bcc L                 4 samples per word
//      str r7,[r5,#0x630] ; str r6,[r5],#4 ; subs r8,r8,#4 ; bgt O
#include <string.h>
#include "gba.h"
#if defined(ARM9) && defined(ODSI_DEV)
#include "../arm9/source/telemetry.h"
#endif

#define M4A_WORDS 27
#define M4A_CRC   0x44E33F54u
#define END_OFF   0x80u                 // END = O - 0x80 (the ble target)
// m4a_core2: room to the ROM page end at a word start (4 samples, each step
// < 128 bytes, + the next byte read). Same value in m4a_core2.s. Was 4096:
// 6.25 % of each 64 KB sample page then ran translated.
#define M4A2_MARGIN 1024u

static u32 m4a_copy[M4A_WORDS];         // the matched code (cheap re-check)
static bool m4a_seen;
static u32 m4a_no_a[2], m4a_no_sum[2];   // v149h: recent non-loop blocks (address, word sum)
#ifdef ODSI_DEV
u32 gba_m4a_nocache;                      // A/B M4ANOCACHE (before v149h)
#else
#define gba_m4a_nocache 0
#endif

static u32 crc32_words(const u32 *w, int n)
{
    u32 c = 0xFFFFFFFFu;
    for (int i = 0; i < n * 4; i++) {
        c ^= (w[i >> 2] >> (8 * (i & 3))) & 0xFF;
        for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1)));
    }
    return ~c;
}

// Is the loop at IWRAM address o (its outer head)?
GBA_NWS(gba_m4a_at) bool gba_m4a_at(const gba_t *g, u32 o)
{
    if ((o >> 24) != 3 || (o & 3)) return false;
    u32 off = o & 0x7FFF;
    if (off + M4A_WORDS * 4 > 0x8000 || off < END_OFF) return false;
    const u32 *p = (const u32 *)&g->iwram[off];
    if (p[0] != 0xE5956000u) return false;              // ldr r6,[r5]
    // v149h: a block with the same first word that is not the loop: remember it (address and
    // a rotate-xor sum of the words), not the bitwise CRC again (Jimmy Neutron: ~2900 ARM9
    // instructions per call). A wrong "no" only loses speed (the block runs translated).
    u32 sum = 0;
    for (int i = 0; i < M4A_WORDS; i++) sum = ((sum << 5) | (sum >> 27)) ^ p[i];
    u32 k = (o >> 2) & 1;
    if (m4a_no_a[k] == o && m4a_no_sum[k] == sum && !gba_m4a_nocache) return false;
    if (m4a_seen) {                                     // word compare (libc memcmp: one byte per step)
        u32 d = 0;
        for (int i = 0; i < M4A_WORDS; i++) d |= p[i] ^ m4a_copy[i];
        if (!d) return true;
    }
    if (crc32_words(p, M4A_WORDS) != M4A_CRC) { m4a_no_a[k] = o; m4a_no_sum[k] = sum; return false; }
    memcpy(m4a_copy, p, sizeof(m4a_copy));
    m4a_seen = true;
    return true;
}

static inline u32 ror8(u32 v) { return (v >> 8) | (v << 24); }

// Sample bytes: a pointer to the current 64 KB cartridge page (reloaded when
// the position leaves it); anything else through the bus (open bus past the
// end, page loads: those can evict pages, so the pointer is forgotten).
static __attribute__((noinline)) const u8 *page_for(gba_t *g, u32 a)
{
    u32 o = a & 0x01FF0000;
    if (o + 0x10000 > g->rom_size) return NULL;
    if (g->rom) return g->rom + o;
    return g->rom_pages[o >> 16];
}

#define SAMPLE(a) ({                                                          \
    u32 a_ = (a), k_ = a_ >> 16;                                              \
    if (__builtin_expect(k_ != pgk, 0)) { pg = page_for(g, a_); pgk = k_; }    \
    s32 v_;                                                                   \
    if (__builtin_expect(pg != NULL, 1)) v_ = (s8)pg[a_ & 0xFFFF];            \
    else { v_ = (s8)gba_read8(g, a_); pgk = 0xFFFFFFFFu; }                    \
    v_; })

// MUL early-termination cycles (1..4) of the multiplier operand.
static inline u32 mul_m(u32 v)
{
    v ^= (u32)((s32)v >> 31);
    return 4u - ((u32)__builtin_clz(v | 0xFF) >> 3);
}

GBA_NWS(sub_flags) static inline u32 sub_flags(u32 a, u32 b)          // NZCV of a - b
{
    u32 r = a - b;
    return (r & 0x80000000u) | (r == 0 ? 0x40000000u : 0) | (a >= b ? 0x20000000u : 0)
           | ((((a ^ b) & (a ^ r)) >> 3) & 0x10000000u);
}

static inline __attribute__((always_inline)) u32 add_flags(u32 a, u32 b)          // NZCV of a + b
{
    u32 r = a + b;
    return (r & 0x80000000u) | (r == 0 ? 0x40000000u : 0) | (r < a ? 0x20000000u : 0)
           | (((~(a ^ b) & (a ^ r)) >> 3) & 0x10000000u);
}

enum { FL_ENTRY, FL_LOOP, FL_OUTER, FL_END };      // which instruction set the flags last

#ifdef ARM9
// The common case in assembly (arm9/source/m4a_core.s; layout shared).
typedef struct {
    u32 r0, r1, ptr, frac, accr, accl, dst, volr, voll, base, cnt, pg_end;      // r0-r11
    u32 count, step, outer, ip, lr, lim, iwram;
    u32 pa, pone, ptwo, pbeq, pback, pout, pend, pdone, iters;
} m4a_s_t;
u32 m4a_core(m4a_s_t *s);
typedef struct {                        // m4a_core2.s (fast path)
    u32 r0, r1, ptr, pos, accr, accl, dst, volr, voll, base, rem, step;           // r0-r11
    u32 count, outer, ip, lr, iwram, kns, k1, k2, kend, wcont, wdone, iters, pg_end;
} m4a2_t;
u32 m4a_core2(m4a2_t *s);
u32 gba_m4a_c, gba_m4a_verify, gba_m4a_v1;   // DEV: C only / compare assembly with C each call / no fast path
#endif

// Runs the loop from pc (O or L) while a whole pass fits: fewer than avail
// cycles and fewer than left instructions. Returns the next pc; *n
// instructions, *x cycles beyond one per instruction. *n = 0: nothing run.
#ifdef ARM9
__attribute__((target("arm"), noinline))
#endif
// at: 1 = pc is the outer head O, 2 = pc is L (both checked by the caller),
// 0 = not checked yet.
static u32 m4a_exec(gba_t *g, u32 pc, u32 avail, u32 left, u32 *n_out, u32 *x_out, bool use_asm, int at)
{
    (void)use_asm;
    *n_out = 0;
    *x_out = 0;
    bool at_o = at ? at == 1 : gba_m4a_at(g, pc);
    u32 o = at_o ? pc : pc - 8;
    if (!at && !at_o && !gba_m4a_at(g, o)) return pc;

    // Costs (code in IWRAM: no prefetch, N = S). cnt counts instructions in
    // bits 0-15 and cycles in bits 16-31.
    u32 f = g->ts32[3], refill = g->tn32[3] + g->ts32[3];
    u32 ldr = f + g->tn32[3] + 1, str = f + g->tn32[3], ldrsb = f + g->tn16[8] + 1;
    // Longest pass from L to the next L: 3 MULs at m = 4, both sample loads,
    // the store and outer-loop part, the two loads at O.
    u32 worst = 32 * f + 12 + 2 * ldrsb + 2 * str + 2 * ldr + 3 * refill;
#define CNT(n, c) ((u32)(n) + ((u32)(c) << 16))
    const u32 pass_a = CNT(11, 11 * f);                               // mul .. beq
    const u32 pass_beq = CNT(0, refill);                              // beq taken
    const u32 pass_end = CNT(3, 3 * f + refill);                      // bic, subs, ble taken
    const u32 pass_one = CNT(8, 3 * f + 3 * f + ldrsb + f);           // bic .. sub, one sample read
    const u32 pass_two = CNT(8, 3 * f + 2 * f + ldrsb + ldrsb + f);   // ... two reads
    const u32 pass_n = CNT(2, 2 * f), pass_back = CNT(0, refill);     // adds, bcc (taken)
    const u32 pass_out = CNT(4, 2 * str + 2 * f);                     // str, str, subs, bgt
    const u32 pass_o = CNT(2, refill + 2 * ldr);                      // bgt taken, ldr, ldr

    u32 r0 = g->r[0], r1 = g->r[1], r2 = g->r[2], r3 = g->r[3], r4 = g->r[4], r5 = g->r[5];
    u32 r6 = g->r[6], r7 = g->r[7], r8 = g->r[8], r9 = g->r[9], sl = g->r[10], fp = g->r[11];
    u32 ip = g->r[12], lr = g->r[14];

    // Preconditions: the buffer in IWRAM away from this code, a sane count.
    u32 buf = r5 & 0x3FFFFFFF, boff = buf & 0x7FFF, code = o & 0x7FFF;   // (counter in r5 bits 30-31)
    u32 span = (r8 & ~3u) + 0x634 + 4;
    if ((buf >> 24) != 3 || (buf & 3) || (at_o && r5 != buf) || (s32)r8 <= 0 || r8 > 0x4000 || boff + span > 0x8000
        || (boff < code + M4A_WORDS * 4 && code < boff + span))
        return pc;

    // A pass starts only while cycles < lim (then it ends below avail), which
    // also keeps instructions below left (instructions <= cycles).
    // The output words this call can store (both halves): written-page marks
    // (conservative: the whole span).
    gba_rmark_host(g->ewram, g->iwram + boff, span);
    u32 lim = avail > worst ? avail - worst : 0;
    if (left <= 64) return pc;
    if (lim > left - 64) lim = left - 64;
    if (lim > 0x7000) lim = 0x7000;
    u32 cnt = 0, exit_pc = o + 8;
    int fk = FL_ENTRY;
    bool read_rom = false, after_load = false, ran = false;
    const u8 *pg = NULL;
    u32 pgk = 0xFFFFFFFFu;
    // Entry at O: the two loads need room together with the first pass.
    if (at_o) {
        if (lim <= 2 * ldr) return pc;
        r6 = *(const u32 *)&g->iwram[boff & 0x7FFC];
        r7 = *(const u32 *)&g->iwram[(boff + 0x630) & 0x7FFC];
        cnt = CNT(2, 2 * ldr);
        after_load = true;
    }
    const u32 lim_cnt = lim << 16;
#ifdef ARM9
    // Assembly while the sample position stays well inside one ROM page.
    const u8 *page;
    // Fast path: every MUL at m = 1 (see m4a_core2.s), constant pass costs.
    if (use_asm && !gba_m4a_v1 && cnt < lim_cnt && (r3 >> 25) == 4 && (s32)r0 == (s8)r0 && (s32)(r0 + r1) == (s8)(r0 + r1)
        && r9 < 0x00800000u && r4 < 0x3F800000u && (page = page_for(g, r3)) != NULL && (r3 & 0xFFFF) < 0x10000 - M4A2_MARGIN) {
        const u32 pa = CNT(11, 11 * f + 3);             // mul .. beq, MULs at m = 1
        m4a2_t s = {
            r0, r1, r3, r9, r6, r7, r5, sl, fp, (u32)(uintptr_t)page - (r3 & 0xFFFF0000u), lim_cnt - cnt, r4,
            r2, r8, ip, lr, (u32)(uintptr_t)g->iwram,
            pa + pass_beq + pass_n + pass_back, pa + pass_one + pass_n + pass_back, pa + pass_two + pass_n + pass_back,
            pa + pass_end, pass_out + pass_o - pass_back, pass_out - pass_back, 0, (r3 | 0xFFFFu) + 1,
        };
        u32 code = m4a_core2(&s);
        u32 ncnt = lim_cnt - s.rem;
        bool moved = ncnt != cnt;
        if (moved) ran = true;
        if (s.ptr != r3) read_rom = true;
        r0 = s.r0; r1 = s.r1; r3 = s.ptr; r9 = s.pos; r6 = s.accr; r7 = s.accl; r5 = s.dst;
        r2 = s.count; r8 = s.outer; ip = s.ip; lr = s.lr;
        cnt = ncnt;
        g->mem_writes += 2 * s.iters;
        if (code == 1) { fk = FL_END; exit_pc = o - END_OFF; after_load = false; goto done; }
        if (code == 2) { fk = FL_OUTER; exit_pc = o + M4A_WORDS * 4; after_load = false; goto done; }
        if (moved) {                    // at L: after bcc (counter bits set) or after the outer loads
            fk = (r5 >> 30) ? FL_LOOP : FL_OUTER;
            after_load = !(r5 >> 30);
        }
    }
    else if (use_asm && cnt < lim_cnt && (r3 >> 25) == 4 && (page = page_for(g, r3)) != NULL
        && (r3 & 0xFFFF) < 0x10000 - 4096) {
        m4a_s_t s = {
            r0, r1, r3, r9, r6, r7, r5, sl, fp, (u32)(uintptr_t)page - (r3 & 0xFFFF0000u), cnt, (r3 | 0xFFFFu) + 1,
            r2, r4, r8, ip, lr, lim_cnt, (u32)(uintptr_t)g->iwram,
            CNT(11, 11 * f + 12), pass_one, pass_two, pass_beq, pass_n + pass_back, pass_n + pass_out + pass_o,
            pass_end, pass_n + pass_out, 0,
        };
        u32 code = m4a_core(&s);
        if (s.cnt != cnt) ran = true;
        if (s.ptr != r3) read_rom = true;
        r0 = s.r0; r1 = s.r1; r3 = s.ptr; r9 = s.frac; r6 = s.accr; r7 = s.accl; r5 = s.dst;
        r2 = s.count; r8 = s.outer; ip = s.ip; lr = s.lr;
        bool moved = s.cnt != cnt;
        cnt = s.cnt;
        g->mem_writes += 2 * s.iters;
        if (code == 1) { fk = FL_END; exit_pc = o - END_OFF; after_load = false; goto done; }
        if (code == 2) { fk = FL_OUTER; exit_pc = o + M4A_WORDS * 4; after_load = false; goto done; }
        if (moved) {                    // at L: after bcc (counter bits set) or after the outer loads
            fk = (r5 >> 30) ? FL_LOOP : FL_OUTER;
            after_load = !(r5 >> 30);
        }
    }
#endif
    while (cnt < lim_cnt) {
        // At L. The samples this pass reads (r3 + adv - 1 and r3 + adv, adv
        // < 512) must be in Game Pak WS0.
        u32 adv = (r9 + r4) >> 23;                      // (mul does not change r9)
        if (__builtin_expect(adv && r3 - 0x08000000u >= 0x02000000u - 1024, 0)) break;
        ran = true;
        after_load = false;
        lr = r9 * r1;
        cnt += mul_m(r1) << 16;
        lr = r0 + (u32)((s32)lr >> 23);
        cnt += mul_m(lr) << 17;                         // two MULs by lr (the sample)
        ip = (sl * lr) & ~0x00FF0000u;
        r6 = ip + ror8(r6);
        ip = (fp * lr) & ~0x00FF0000u;
        r7 = ip + ror8(r7);
        r9 += r4;
        lr = r9 >> 23;
        cnt += pass_a;
        if (!lr) {
            cnt += pass_beq;
        } else {
            r9 &= ~0x3F800000u;
            if (__builtin_expect((s32)r2 <= (s32)lr, 0)) {   // subs r2, r2, lr ; ble END
                r2 -= lr;
                cnt += pass_end;
                fk = FL_END;
                exit_pc = o - END_OFF;
                break;
            }
            r2 -= lr;
            lr -= 1;
            read_rom = true;
            if (!lr) {
                r0 += r1;                               // addeq; ldrsbne skipped
                cnt += pass_one;
            } else {
                r3 += lr;
                r0 = (u32)SAMPLE(r3);
                cnt += pass_two;
            }
            r3 += 1;
            r1 = (u32)SAMPLE(r3) - r0;
        }
        // N: adds r5,r5,#0x40000000 ; bcc L
        cnt += pass_n;
        if (__builtin_expect(r5 < 0xC0000000u, 1)) {    // bcc taken (no carry)
            r5 += 0x40000000u;
            cnt += pass_back;
            fk = FL_LOOP;
            continue;
        }
        r5 += 0x40000000u;
        u32 w = r5 & 0x7FFC;
        *(u32 *)&g->iwram[(w + 0x630) & 0x7FFC] = r7;
        *(u32 *)&g->iwram[w] = r6;
        g->mem_writes += 2;
        r5 += 4;
        fk = FL_OUTER;
        cnt += pass_out;
        if ((s32)r8 <= 4) {                             // subs r8, r8, #4 ; bgt not taken
            r8 -= 4;
            exit_pc = o + M4A_WORDS * 4;
            break;
        }
        r8 -= 4;
        r6 = *(const u32 *)&g->iwram[r5 & 0x7FFC];
        r7 = *(const u32 *)&g->iwram[(r5 + 0x630) & 0x7FFC];
        cnt += pass_o;
        after_load = true;
    }
done: __attribute__((unused));
    if (!ran && !at_o) return pc;
    u32 n = cnt & 0xFFFF, c = cnt >> 16;
    if (!n) return pc;
    g->r[0] = r0; g->r[1] = r1; g->r[2] = r2; g->r[3] = r3; g->r[5] = r5;
    g->r[6] = r6; g->r[7] = r7; g->r[8] = r8; g->r[9] = r9; g->r[12] = ip; g->r[14] = lr;
    u32 flags = g->nzcv;
    if (fk == FL_LOOP) flags = add_flags(r5 - 0x40000000u, 0x40000000u);
    else if (fk == FL_OUTER) flags = sub_flags(r8 + 4, 4);
    else if (fk == FL_END) flags = sub_flags(r2 + lr, lr);
    g->nzcv = (g->nzcv & 0x0FFFFFFFu) | (flags & 0xF0000000u);
    *n_out = n;
    *x_out = c - n;
    return exit_pc;
}

#if defined(ARM9) && defined(ODSI_DEV)
// DEV M4AVERIFY: run assembly and C from the same state and compare registers,
// flags, counts and the output buffer (the C result is kept).
static u32 vbuf0[0x4000 / 4 + 0x200], vbuf1[0x4000 / 4 + 0x200], m4a_checks, m4a_bad;
static u32 m4a_check(gba_t *g, u32 pc, u32 avail, u32 left, u32 *n_out, u32 *x_out)
{
    u32 r5 = g->r[5] & 0x3FFFFFFF, off = r5 & 0x7FFC, len = (g->r[8] & ~3u) + 0x638;
    if ((r5 >> 24) != 3 || g->r[8] > 0x4000 || off + len > 0x8000)
        return m4a_exec(g, pc, avail, left, n_out, x_out, false, 0);
    u32 reg0[16], nz0 = g->nzcv, mw0 = g->mem_writes; u8 pf0 = g->pf_c, ns0 = g->t_nseq;
    memcpy(reg0, g->r, sizeof(reg0));
    memcpy(vbuf0, g->iwram + off, len);
    u32 an, ax, apc = m4a_exec(g, pc, avail, left, &an, &ax, true, 0);
    u32 reg1[16], nz1 = g->nzcv, mw1 = g->mem_writes; u8 pf1 = g->pf_c, ns1 = g->t_nseq;
    memcpy(reg1, g->r, sizeof(reg1));
    memcpy(vbuf1, g->iwram + off, len);
    memcpy(g->r, reg0, sizeof(reg0)); g->nzcv = nz0; g->mem_writes = mw0; g->pf_c = pf0; g->t_nseq = ns0;
    memcpy(g->iwram + off, vbuf0, len);
    u32 npc = m4a_exec(g, pc, avail, left, n_out, x_out, false, 0);
    m4a_checks++;
    bool bad = npc != apc || *n_out != an || *x_out != ax || g->nzcv != nz1 || g->pf_c != pf1 || g->t_nseq != ns1
               || g->mem_writes != mw1 || memcmp(g->r, reg1, sizeof(reg1)) || memcmp(g->iwram + off, vbuf1, len);
    if (bad && m4a_bad++ < 20)
        TRAPLOG("M4A_VERIFY", "pc=%08lx npc=%08lx/%08lx n=%lu/%lu x=%lu/%lu nzcv=%08lx/%08lx", (unsigned long)pc,
                (unsigned long)apc, (unsigned long)npc, (unsigned long)an, (unsigned long)*n_out, (unsigned long)ax,
                (unsigned long)*x_out, (unsigned long)nz1, (unsigned long)g->nzcv);
    if (!(m4a_checks & 1023))
        TRAPLOG("M4A_CHECKS", "checks=%lu bad=%lu", (unsigned long)m4a_checks, (unsigned long)m4a_bad);
    return npc;
}
#endif

#ifdef ARM9
// Lean fast path (release: ITCM): only the m4a_core2 case of m4a_exec, same
// code and results. When a condition fails, or after m4a_core2 stops at L,
// nothing more runs here: the caller runs the translated loop (exact too).
// The caller has checked the code at pc (at: 1 = outer head O, 2 = L).
// On the DSi the main-RAM wrapper m4a_exec cost more than the mixing
// (DSi pc samples, v6_dev: m4a_exec 4.4 %, m4a_core2 ~2.5 %).
#if defined(ARM9) && defined(__NDS__)
__attribute__((optimize("Os")))     // ITCM: size first (the stubs share the tail)
#endif
GBA_M4AMIX u32 gba_m4a_fast(gba_t *g, u32 pc, int at, u32 avail, u32 left, u32 *n_out, u32 *x_out)
{
    *n_out = 0;
    *x_out = 0;
    bool at_o = at == 1;
    u32 o = at_o ? pc : pc - 8;
    u32 r0 = g->r[0], r1 = g->r[1], r3 = g->r[3], r4 = g->r[4], r5 = g->r[5], r8 = g->r[8], r9 = g->r[9];
    if ((r3 >> 25) != 4 || (s32)r0 != (s8)r0 || (s32)(r0 + r1) != (s8)(r0 + r1) || r9 >= 0x00800000u
        || r4 >= 0x3F800000u || (r3 & 0xFFFF) >= 0x10000 - M4A2_MARGIN || left <= 64)
        return pc;
    u32 buf = r5 & 0x3FFFFFFF, boff = buf & 0x7FFF, code = o & 0x7FFF;
    u32 span = (r8 & ~3u) + 0x634 + 4;
    const u32 reg = buf >> 24;                          // T206: a buffer in EWRAM too, in one 32 KB window (Pokemon Pinball RZ: 1,150 refusals per frame)
    if ((reg != 3 && reg != 2) || (buf & 3) || (at_o && r5 != buf) || (s32)r8 <= 0 || r8 > 0x4000 || boff + span > 0x8000
        || (reg == 3 && boff < code + M4A_WORDS * 4 && code < boff + span))
        return pc;
    u32 po = r3 & 0x01FF0000;                           // page_for, inline (no main-RAM call)
    const u8 *page = po + 0x10000 > g->rom_size ? NULL : g->rom ? g->rom + po : g->rom_pages[po >> 16];
    if (!page) return pc;
    u32 f = g->ts32[3], refill = g->tn32[3] + g->ts32[3];
    u8 *ram = reg == 3 ? g->iwram : g->ewram + (buf & 0x38000);
    u32 ldr = f + g->tn32[reg] + 1, str = f + g->tn32[reg], ldrsb = f + g->tn16[8] + 1;
    u32 worst = 32 * f + 12 + 2 * ldrsb + 2 * str + 2 * ldr + 3 * refill;
    u32 lim = avail > worst ? avail - worst : 0;
    if (lim > left - 64) lim = left - 64;
    if (lim > 0x7000) lim = 0x7000;
    u32 cnt = 0;
    u32 r6 = g->r[6], r7 = g->r[7];
    if (at_o) {
        if (lim <= 2 * ldr) return pc;
        cnt = CNT(2, 2 * ldr);
    }
    const u32 lim_cnt = lim << 16;
    if (cnt >= lim_cnt) return pc;
    gba_rmark_host(g->ewram, ram + boff, span);
    if (at_o) {
        r6 = *(const u32 *)&ram[boff & 0x7FFC];
        r7 = *(const u32 *)&ram[(boff + 0x630) & 0x7FFC];
    }
    const u32 pass_beq = CNT(0, refill), pass_end = CNT(3, 3 * f + refill);
    const u32 pass_one = CNT(8, 3 * f + 3 * f + ldrsb + f), pass_two = CNT(8, 3 * f + 2 * f + ldrsb + ldrsb + f);
    const u32 pass_n = CNT(2, 2 * f), pass_back = CNT(0, refill);
    const u32 pass_out = CNT(4, 2 * str + 2 * f), pass_o = CNT(2, refill + 2 * ldr);
    const u32 pa = CNT(11, 11 * f + 3);                 // mul .. beq, MULs at m = 1
    m4a2_t s = {
        r0, r1, r3, r9, r6, r7, r5, g->r[10], g->r[11], (u32)(uintptr_t)page - (r3 & 0xFFFF0000u), lim_cnt - cnt, r4,
        g->r[2], r8, g->r[12], g->r[14], (u32)(uintptr_t)ram,
        pa + pass_beq + pass_n + pass_back, pa + pass_one + pass_n + pass_back, pa + pass_two + pass_n + pass_back,
        pa + pass_end, pass_out + pass_o - pass_back, pass_out - pass_back, 0, (r3 | 0xFFFFu) + 1,
    };
    u32 rc = m4a_core2(&s);
    u32 ncnt = lim_cnt - s.rem;
    bool moved = ncnt != cnt;
    u32 exit_pc = o + 8;
    int fk = FL_ENTRY;
    bool after_load = at_o;
    if (rc == 1) { fk = FL_END; exit_pc = o - END_OFF; after_load = false; }
    else if (rc == 2) { fk = FL_OUTER; exit_pc = o + M4A_WORDS * 4; after_load = false; }
    else if (moved) { fk = (s.dst >> 30) ? FL_LOOP : FL_OUTER; after_load = !(s.dst >> 30); }
    else if (!at_o) return pc;                          // nothing ran (marks: conservative, harmless)
    u32 n = ncnt & 0xFFFF, c = ncnt >> 16;
    if (!n) return pc;
    g->mem_writes += 2 * s.iters;
    g->r[0] = s.r0; g->r[1] = s.r1; g->r[2] = s.count; g->r[3] = s.ptr; g->r[5] = s.dst;
    g->r[6] = s.accr; g->r[7] = s.accl; g->r[8] = s.outer; g->r[9] = s.pos; g->r[12] = s.ip; g->r[14] = s.lr;
    u32 flags = g->nzcv;
    if (fk == FL_LOOP) flags = add_flags(s.dst - 0x40000000u, 0x40000000u);
    else if (fk == FL_OUTER) flags = sub_flags(s.outer + 4, 4);
    else if (fk == FL_END) flags = sub_flags(s.count + s.lr, s.lr);
    g->nzcv = (g->nzcv & 0x0FFFFFFFu) | (flags & 0xF0000000u);
    *n_out = n;
    *x_out = c - n;
    return exit_pc;
}
// T270: gba_m4a_fast for a sample page that is there in part: it stops at the end of the pieces. A copy: the other one keeps its size (NWRAM).
__attribute__((noinline, target("arm"), optimize("Os"), section(".latez"))) static u32 gba_m4a_part(gba_t *g, u32 pc, int at, u32 avail, u32 left, u32 *n_out, u32 *x_out)
{
    *n_out = 0;
    *x_out = 0;
    bool at_o = at == 1;
    u32 o = at_o ? pc : pc - 8;
    u32 r0 = g->r[0], r1 = g->r[1], r3 = g->r[3], r4 = g->r[4], r5 = g->r[5], r8 = g->r[8], r9 = g->r[9];
    if ((r3 >> 25) != 4 || (s32)r0 != (s8)r0 || (s32)(r0 + r1) != (s8)(r0 + r1) || r9 >= 0x00800000u
        || r4 >= 0x3F800000u || (r3 & 0xFFFF) >= 0x10000 - M4A2_MARGIN || left <= 64)
        return pc;
    u32 buf = r5 & 0x3FFFFFFF, boff = buf & 0x7FFF, code = o & 0x7FFF;
    u32 span = (r8 & ~3u) + 0x634 + 4;
    const u32 reg = buf >> 24;                          // T206: a buffer in EWRAM too, in one 32 KB window (Pokemon Pinball RZ: 1,150 refusals per frame)
    if ((reg != 3 && reg != 2) || (buf & 3) || (at_o && r5 != buf) || (s32)r8 <= 0 || r8 > 0x4000 || boff + span > 0x8000
        || (reg == 3 && boff < code + M4A_WORDS * 4 && code < boff + span))
        return pc;
    u32 po = r3 & 0x01FF0000;                           // page_for, inline (no main-RAM call)
    const u8 *page = po + 0x10000 > g->rom_size ? NULL : g->rom ? g->rom + po : g->rom_pages[po >> 16];
    u32 pend = (r3 | 0xFFFFu) + 1;
    if (!page && (po + 0x10000 > g->rom_size || !(page = gba_rom_part(g, r3, &pend)))) return pc;
    u32 f = g->ts32[3], refill = g->tn32[3] + g->ts32[3];
    u8 *ram = reg == 3 ? g->iwram : g->ewram + (buf & 0x38000);
    u32 ldr = f + g->tn32[reg] + 1, str = f + g->tn32[reg], ldrsb = f + g->tn16[8] + 1;
    u32 worst = 32 * f + 12 + 2 * ldrsb + 2 * str + 2 * ldr + 3 * refill;
    u32 lim = avail > worst ? avail - worst : 0;
    if (lim > left - 64) lim = left - 64;
    if (lim > 0x7000) lim = 0x7000;
    u32 cnt = 0;
    u32 r6 = g->r[6], r7 = g->r[7];
    if (at_o) {
        if (lim <= 2 * ldr) return pc;
        cnt = CNT(2, 2 * ldr);
    }
    const u32 lim_cnt = lim << 16;
    if (cnt >= lim_cnt) return pc;
    gba_rmark_host(g->ewram, ram + boff, span);
    if (at_o) {
        r6 = *(const u32 *)&ram[boff & 0x7FFC];
        r7 = *(const u32 *)&ram[(boff + 0x630) & 0x7FFC];
    }
    const u32 pass_beq = CNT(0, refill), pass_end = CNT(3, 3 * f + refill);
    const u32 pass_one = CNT(8, 3 * f + 3 * f + ldrsb + f), pass_two = CNT(8, 3 * f + 2 * f + ldrsb + ldrsb + f);
    const u32 pass_n = CNT(2, 2 * f), pass_back = CNT(0, refill);
    const u32 pass_out = CNT(4, 2 * str + 2 * f), pass_o = CNT(2, refill + 2 * ldr);
    const u32 pa = CNT(11, 11 * f + 3);                 // mul .. beq, MULs at m = 1
    m4a2_t s = {
        r0, r1, r3, r9, r6, r7, r5, g->r[10], g->r[11], (u32)(uintptr_t)page - (r3 & 0xFFFF0000u), lim_cnt - cnt, r4,
        g->r[2], r8, g->r[12], g->r[14], (u32)(uintptr_t)ram,
        pa + pass_beq + pass_n + pass_back, pa + pass_one + pass_n + pass_back, pa + pass_two + pass_n + pass_back,
        pa + pass_end, pass_out + pass_o - pass_back, pass_out - pass_back, 0, pend,
    };
    u32 rc = m4a_core2(&s);
    u32 ncnt = lim_cnt - s.rem;
    bool moved = ncnt != cnt;
    u32 exit_pc = o + 8;
    int fk = FL_ENTRY;
    bool after_load = at_o;
    if (rc == 1) { fk = FL_END; exit_pc = o - END_OFF; after_load = false; }
    else if (rc == 2) { fk = FL_OUTER; exit_pc = o + M4A_WORDS * 4; after_load = false; }
    else if (moved) { fk = (s.dst >> 30) ? FL_LOOP : FL_OUTER; after_load = !(s.dst >> 30); }
    else if (!at_o) return pc;                          // nothing ran (marks: conservative, harmless)
    u32 n = ncnt & 0xFFFF, c = ncnt >> 16;
    if (!n) return pc;
    g->mem_writes += 2 * s.iters;
    g->r[0] = s.r0; g->r[1] = s.r1; g->r[2] = s.count; g->r[3] = s.ptr; g->r[5] = s.dst;
    g->r[6] = s.accr; g->r[7] = s.accl; g->r[8] = s.outer; g->r[9] = s.pos; g->r[12] = s.ip; g->r[14] = s.lr;
    u32 flags = g->nzcv;
    if (fk == FL_LOOP) flags = add_flags(s.dst - 0x40000000u, 0x40000000u);
    else if (fk == FL_OUTER) flags = sub_flags(s.outer + 4, 4);
    else if (fk == FL_END) flags = sub_flags(s.count + s.lr, s.lr);
    g->nzcv = (g->nzcv & 0x0FFFFFFFu) | (flags & 0xF0000000u);
    *n_out = n;
    *x_out = c - n;
    return exit_pc;
}
// The mixer from the translator: the page of its samples is whole (nearly always), or there in part.
__attribute__((noinline, long_call, target("arm"), section(".latez"))) u32 gba_m4a_any(gba_t *g, u32 pc, int at, u32 avail, u32 left, u32 *n_out, u32 *x_out)
{
    u32 a = g->r[3];
    return (a >> 25) != 4 || g->rom || g->rom_pages[(a & 0x01FFFFFF) >> 16] ? gba_m4a_fast(g, pc, at, avail, left, n_out, x_out) : gba_m4a_part(g, pc, at, avail, left, n_out, x_out);
}
#endif

// pc already checked by the caller (at: 1 = outer head O, 2 = L): no second
// compare of the loop code.
u32 gba_m4a_run_at(gba_t *g, u32 pc, int at, u32 avail, u32 left, u32 *n_out, u32 *x_out)
{
#if defined(ARM9) && defined(ODSI_DEV)
    if (gba_m4a_verify || gba_m4a_c) return gba_m4a_run(g, pc, avail, left, n_out, x_out);
#endif
#ifdef ARM9
    return m4a_exec(g, pc, avail, left, n_out, x_out, true, at);
#else
    return m4a_exec(g, pc, avail, left, n_out, x_out, false, at);
#endif
}

u32 gba_m4a_run(gba_t *g, u32 pc, u32 avail, u32 left, u32 *n_out, u32 *x_out)
{
#if defined(ARM9) && defined(ODSI_DEV)
    if (gba_m4a_verify) return m4a_check(g, pc, avail, left, n_out, x_out);
#endif
#ifdef ARM9
    return m4a_exec(g, pc, avail, left, n_out, x_out, !gba_m4a_c, 0);
#else
    return m4a_exec(g, pc, avail, left, n_out, x_out, false, 0);
#endif
}
