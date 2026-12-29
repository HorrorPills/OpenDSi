// T378: sprite and tile memory that changes while the picture is drawn. The DS shows a picture later than the core makes it, and it copied the
// memories as they are at line 160: a game that uses one sprite several times, or that changes a tile below a line, showed only the last state.
// Now: gba_mw_poll compares sprites and written tile blocks of line 0 and line 160 in some pictures. Found: these words are compared at each line
// event (pw_check, the palette watch), each change goes to a list with its line. The frontend shows the state of line 0 and puts the changes in
// place in the HBlank of their lines. Nothing here changes the GBA state; a game without such changes pays the look (1 KB in every 7th or 61st picture).
#pragma once
#define MW_ON 0x200u                                        // in gba_pw
#define MW_RUNS 1600                                        // T392 (128): colours on every line
#define MW_WORDS 4096
#define MW_BLK 4                                            // tile blocks of 1 KB
#define MW_EARLY 8                                          // only changes above this line: the game was late, the whole picture has the last state
typedef struct { u8 line, vram; u16 to, n, at; } mw_run;    // vram 0 sprites, 1 tiles, 2 colours; to: first word (sprites and colours 0-255, tiles 0-24575); n words from w[at] on
typedef struct { u32 n, nw; mw_run r[MW_RUNS]; u32 w[MW_WORDS]; } mw_log;
extern mw_log gba_mw[3]; extern u8 gba_mw_w, gba_mw_new;                // gba_mw_w: the list the core writes
extern u32 gba_mw_s[(1 + MW_BLK) * 256];                    // the state of line 0: sprites, tile blocks
#define MW_CODE __attribute__((noinline, long_call, section(".twlz.text"), target("thumb"), optimize("O2")))
#define MW_ARM __attribute__((noinline, long_call, section(".twlz.text"), target("arm"), optimize("O2")))
#define MW_BSS __attribute__((section(".twl.bss")))
mw_log *gba_mw_end(gba_t *g) __attribute__((long_call)); void gba_mw_fold(gba_t *g) __attribute__((long_call));
bool gba_mw_add(mw_log *l, u32 line, u32 vram, u32 to, u32 n, const u32 *s) __attribute__((long_call)); const u32 *gba_mw_start(u32 to) __attribute__((long_call));
bool gba_mw_pal0(mw_log *l) __attribute__((long_call)); extern u32 gba_mw_ps[256];          // T392: the colours of line 0
#ifdef MW_CORE
mw_log gba_mw[3] __attribute__((section(".twl.bss"), aligned(32))); u8 gba_mw_w MW_BSS, gba_mw_new MW_BSS;
u32 gba_mw_s[(1 + MW_BLK) * 256] __attribute__((section(".twl.bss"), aligned(32)));
static u32 mw_c[(1 + MW_BLK) * 256] __attribute__((section(".twl.bss"), aligned(32))), mw_h[(1 + MW_BLK) * 256] __attribute__((section(".twl.bss"), aligned(32)));
static u32 mw_acc[3] MW_BSS, mw_hacc[3] MW_BSS;
static u16 mw_lo MW_BSS, mw_hi MW_BSS, mw_nlo MW_BSS, mw_nhi MW_BSS, mw_age MW_BSS, mw_rest MW_BSS;
static u8 mw_b[MW_BLK] MW_BSS, mw_nb[MW_BLK] MW_BSS, mw_hb[MW_BLK] MW_BSS, mw_bn MW_BSS, mw_nbn MW_BSS, mw_hn MW_BSS, mw_ok MW_BSS, mw_full MW_BSS, mw_bad MW_BSS, mw_hunt MW_BSS;
static u32 mw_pl[2][5] MW_BSS; static u16 mw_rs[2] MW_BSS; static u8 mw_sc[2] MW_BSS, mw_ag[2] MW_BSS, mw_ls[2] MW_BSS, mw_cn[2] MW_BSS;      // T383, [0] sprites, [1] tiles: lines of the last change, pictures to rest, points against (lines, seldom), pictures since the last change, changes
// T392: colours. mw_pi: the words that are compared (mw_pn in this picture, mw_npn from the next one on); mw_pb: all words that ever changed inside a picture
u32 gba_mw_ps[256] __attribute__((section(".twl.bss"), aligned(32))); static u32 mw_pc[256] __attribute__((section(".twl.bss"), aligned(32))), mw_pb[8] MW_BSS, mw_pa[8] MW_BSS, mw_pr[8] MW_BSS, mw_pr0[8] MW_BSS;    // mw_pr, mw_pr0: changed in this / the last 64 pictures
static u8 mw_pi[256] MW_BSS; static u16 mw_pn MW_BSS, mw_npn MW_BSS, mw_pq MW_BSS, mw_pw MW_BSS; static u8 mw_plk MW_BSS, mw_learn MW_BSS, mw_want MW_BSS, mw_new MW_BSS, mw_p0 MW_BSS, mw_pg MW_BSS, mw_see MW_BSS, mw_seen MW_BSS, mw_drop MW_BSS;    // mw_new: the set grew; mw_p0: 1: the backdrop comes by HBlank DMA (lnlog_hbpal), its own way; mw_pq: pictures without a change; mw_pw: pictures until the next learning picture; mw_plk: looks with a change in this picture
static u16 mw_xl[2] MW_BSS, mw_xh[2] MW_BSS; static u8 mw_xn MW_BSS;      // T397: sprite words changed in this / the last 32 pictures (xh 0: none)
u32 gba_mw_stat[4] MW_BSS;                                  // pictures with a list, runs, given up, looks that found something
MW_ARM bool gba_mw_add(mw_log *l, u32 line, u32 vram, u32 to, u32 n, const u32 *s)
{
    if (l->n >= MW_RUNS || l->nw + n > MW_WORDS) return false;
    mw_run *r = &l->r[l->n++];
    r->line = (u8)line; r->vram = (u8)vram; r->to = (u16)to; r->n = (u16)n; r->at = (u16)l->nw;
    u32 *d = l->w + l->nw; l->nw += n;
    while (n--) *d++ = *s++;
    return true;
}
// p: memory now, c: as seen last; units of two words, a gap of one unit stays in the run
MW_ARM static bool mw_scan(mw_log *l, u32 v, u32 vram, u32 to, const u32 *p, u32 *c, u32 n)
{
    u32 a = ~0u, z = 0; bool any = false;
    for (u32 i = 0; i < n; i += 2) {
        u32 x = p[i], y = p[i + 1];
        if (!((x ^ c[i]) | (y ^ c[i + 1]))) continue;
        c[i] = x; c[i + 1] = y; any = true;
        if (a != ~0u && i > z + 2) { if (!gba_mw_add(l, v, vram, to + a, z - a, p + a)) mw_full = 1; a = ~0u; }
        if (a == ~0u) a = i;
        z = i + 2;
    }
    if (a != ~0u && !gba_mw_add(l, v, vram, to + a, z - a, p + a)) mw_full = 1;
    return any;
}
MW_ARM static bool mw_pscan(mw_log *l, u32 v, const u32 *p)          // T392: neighbours are one run
{
    u32 a = 0, n = 0; bool any = false; const u8 *q = mw_pi + mw_p0;
    for (u32 k = mw_pn - mw_p0; k; k--) {
        u32 w = *q++, x = p[w];
        if (x == mw_pc[w]) continue;
        mw_pc[w] = x; mw_pr[w >> 5] |= 1u << (w & 31); any = true;
        if (n && w == a + n) { n++; continue; }
        if (n && !gba_mw_add(l, v, 2, a, n, p + a)) mw_full = 1;
        a = w; n = 1;
    }
    if (n && !gba_mw_add(l, v, 2, a, n, p + a)) mw_full = 1;
    return any;
}
MW_CODE static void mw_plist(void)                          // the words of mw_pb
{
    u32 n = 0;
    for (u32 w = 0; w < 256; w++) if (mw_pb[w >> 5] >> (w & 31) & 1) mw_pi[n++] = (u8)w;
    mw_npn = (u16)n;
}
MW_CODE static void mw_back(void)                            // T395: the colours that still change fit into one range: rows by DMA again from the picture after the next one on
{
    u32 lo = 256, hi = 0;
    for (u32 w = 0; w < 256; w++) if (mw_pb[w >> 5] >> (w & 31) & 1) { if (lo == 256) lo = w; hi = w + 1; }
    if (!hi || hi - lo > PW_W) return;
    if (!(mw_p0 && hi == 1)) gba_pw_new = lo * 2 | (hi - lo) * 2 << 16;
    mw_drop = 2;
}
MW_CODE bool gba_mw_pal0(mw_log *l)                         // line 0 of the watched words, for the VBlank
{
    for (u32 k = 0; k < mw_npn; ) { u32 a = mw_pi[k], n = 1; while (k + n < mw_npn && mw_pi[k + n] == a + n) n++; if (!gba_mw_add(l, 255, 2, a, n, gba_mw_ps + a)) return false; k += n; }
    return true;
}
// A look (every 32 lines of some pictures) found changed words from i on. True: the change list has the colours, the older ways (DMA rows, bands) are off.
MW_CODE static bool mw_look(const u32a *p, const u32 *ref, u32 i)
{
    u32 lo = 256, hi = 0, n = 0; bool more = false;
    for (; i < 256; i++) if (p[i] != ref[i]) { mw_pa[i >> 5] |= 1u << (i & 31); if (!(mw_pb[i >> 5] >> (i & 31) & 1)) more = true; }
    mw_plk++;
    if (mw_npn || mw_want || mw_new) { if (more) { mw_new = 1; if (!mw_pw) mw_want = 1; for (i = 0; i < 8; i++) { mw_pb[i] |= mw_pa[i]; mw_pr[i] |= mw_pa[i]; } } return true; }
    if (mw_rest) return false;
    for (i = 0; i < 256; i++) if (mw_pa[i >> 5] >> (i & 31) & 1) { if (lo == 256) lo = i; hi = i + 1; n++; }
    if (hi - lo <= PW_W || !(n < 16 || mw_plk >= 3 || ((gba_pw & PS_ON) && ps_full))) return false;       // one range or a whole palette in at most two places: as before
    if (!mw_seen) { mw_seen = 1; mw_see += 8; gba_pw |= 0x400; }             // T395: the first find in this picture; 0x400: a look in every 5th picture now
    if (mw_see < 15) return false;                           // seen in three looks one after the other, or in four of seven (an effect in every second picture)
    mw_see = 0; gba_pw &= ~0x400u;
    mw_new = 1; if (more && !mw_pw) mw_want = 1;
    for (i = 0; i < 8; i++) { mw_pb[i] = mw_pr[i] = mw_pa[i]; mw_pr0[i] = 0; }
    mw_pg = 0;
    if (!(gba_pw & MW_ON)) { gba_pw |= MW_ON; mw_ok = 0; mw_age = 0; }
    return true;
}
static inline __attribute__((always_inline)) bool mw_mark(gba_t *g, u32 b)                 // was the block written since the last look?
{
    u32 m = 1u << (b & 31); bool w = !gba_vmark[b] || (g->vram_dirty[b >> 5] & m);
    if (w) { gba_vmark[b] = 1; g->vram_dirty[b >> 5] &= ~m; mw_acc[b >> 5] |= m; }
    return w;
}
MW_CODE static void mw_take(gba_t *g)
{
    mw_lo = mw_nlo; mw_hi = mw_nhi; mw_bn = mw_nbn; memcpy(mw_b, mw_nb, MW_BLK);
    if (mw_drop && !--mw_drop) { mw_npn = 0; mw_want = mw_new = 0; }
    if (!mw_drop && (mw_want | mw_new)) {                                 // from this picture on the list has the colours, not the older ways (rows by DMA, bands)
        gba_pw &= ~(PS_ON | 0xFFu); gba_pw_new = 0; ps_ok = ps_idle = 0; ps_age = 0; pw_line = pw_hit = 0; mw_pq = 0;
        if (mw_want) { mw_learn = 1; mw_pw = 128; for (u32 w = 0; w < 256; w++) mw_pi[w] = (u8)w; mw_npn = 256; } else if (!mw_learn) mw_plist();
        mw_want = mw_new = 0;
    }
    mw_p0 = mw_npn && !mw_pi[0] && g->frames - gba_hbpal_f <= 1;
    if ((mw_pn = mw_npn)) { memcpy(gba_mw_ps, g->pal, 1024); memcpy(mw_pc, g->pal, 1024); }
    mw_log *l = &gba_mw[gba_mw_w]; l->n = l->nw = 0; mw_full = 0; mw_ok = 1;
    if (mw_hi > mw_lo) { memcpy(gba_mw_s + mw_lo, g->oam + 4 * mw_lo, 4u * (mw_hi - mw_lo)); memcpy(mw_c + mw_lo, g->oam + 4 * mw_lo, 4u * (mw_hi - mw_lo)); }
    for (u32 k = 0; k < mw_bn; k++) { mw_mark(g, mw_b[k]); memcpy(gba_mw_s + 256 * (k + 1), g->vram + 1024 * mw_b[k], 1024); memcpy(mw_c + 256 * (k + 1), g->vram + 1024 * mw_b[k], 1024); }
}
MW_CODE static void mw_step(gba_t *g, u32 cyc)              // pw_check: before the event moves the line
{
    u32 v = g->vcount;
    if (v >= 159) {                                         // VBlank: the state when line 0 starts (a step can be many lines long; cyc 0: one line end)
        u32 c = g->line_cycle + cyc;
        for (v++; c >= 2 * CYC_LINE; c -= CYC_LINE) v++;
        if (v >= LINES) mw_take(g);
        return;
    }
    if (!mw_ok) { if (!(mw_want | mw_new)) mw_take(g); return; }       // T392: new colours: from line 0 of the next picture on
    mw_log *l = &gba_mw[gba_mw_w]; bool any = false;
    if (!(IO16(g, 4) & 2)) {                                // written before the HBlank, nearly always at the start of the line (interrupt, line wait): the line itself has it
        if (!v) { if (!l->n) mw_take(g); return; }
        v--;
    }
    if (mw_hi > mw_lo) any = mw_scan(l, v, 0, mw_lo, (const u32 *)(const void *)g->oam + mw_lo, mw_c + mw_lo, mw_hi - mw_lo);
    for (u32 k = 0; k < mw_bn; k++) if (mw_mark(g, mw_b[k])) any |= mw_scan(l, v, 1, 256u * mw_b[k], (const u32 *)(const void *)(g->vram + 1024 * mw_b[k]), mw_c + 256 * (k + 1), 256);
    if (mw_pn) any |= mw_pscan(l, v, (const u32 *)(const void *)g->pal);
    if (any) pw_late(g, cyc);
}
MW_CODE void gba_mw_fold(gba_t *g) { for (u32 w = 0; w < 3; w++) { g->vram_dirty[w] |= mw_acc[w]; mw_acc[w] = 0; } }    // before the copy of the tiles
MW_CODE static void mw_off(u32 rest) { gba_pw &= ~MW_ON; mw_nlo = 256; mw_nhi = 0; mw_nbn = 0; mw_ok = mw_bad = 0; mw_age = 0; mw_rest = (u16)rest; mw_npn = 0; mw_learn = mw_want = mw_new = mw_drop = 0; }
MW_CODE static void mw_judge(const mw_log *l)                // T383
{
    for (u32 k = 0; k < 2; k++) {
        if (k ? !mw_nbn : mw_nhi <= mw_nlo) continue;
        u32 m[5] = { 0, 0, 0, 0, 0 }, n = 0, h = 0; bool drop = false;
        for (u32 i = 0; i < l->n; i++) {
            u32 y = l->r[i].line;
            if (l->r[i].vram != k || y >= 160 || (m[y >> 5] >> (y & 31) & 1)) continue;
            m[y >> 5] |= 1u << (y & 31); n++;
            u32 w = k ? 1 : 2;
            for (u32 z = y < w ? 0 : y - w; z <= y + w && z < 160; z++) if (mw_pl[k][z >> 5] >> (z & 31) & 1) { h++; break; }
        }
        if (!n) { if (mw_ls[k] < 255) mw_ls[k]++; if (++mw_ag[k] > 40) { drop = true; if (mw_ls[k] <= 40 && mw_cn[k] >= 4) mw_rs[k] = 600; } }       // seldom (less than 1 of 5 pictures): not an effect; none any more: free at once
        else {
            mw_ls[k] = 0; if (mw_cn[k] < 255) mw_cn[k]++; mw_ag[k] = mw_ag[k] > 4 ? mw_ag[k] - 4 : 0; memcpy(mw_pl[k], m, sizeof m);
            if (k ? n > 6 || (n > 2 && 2 * h < n) : 2 * h < n) { if ((mw_sc[k] += 2) > 20) { drop = true; mw_rs[k] = 600; } }
            else if (mw_sc[k]) mw_sc[k]--;
        }
        if (!drop) continue;
        mw_sc[k] = mw_ag[k] = mw_ls[k] = mw_cn[k] = 0;
        if (k) mw_nbn = 0; else { mw_nlo = 256; mw_nhi = 0; }
    }
    if (mw_nhi > mw_nlo) {                                  // T397
        for (u32 i = 0; i < l->n; i++) if (!l->r[i].vram) { u32 a = l->r[i].to, z = a + l->r[i].n; if (!mw_xh[0] || a < mw_xl[0]) mw_xl[0] = (u16)a; if (z > mw_xh[0]) mw_xh[0] = (u16)z; }
        if (++mw_xn >= 32) {
            mw_xn = 0; u32 a = mw_xl[0], z = mw_xh[0];
            if (mw_xh[1]) { if (!z || mw_xl[1] < a) a = mw_xl[1]; if (mw_xh[1] > z) z = mw_xh[1]; }
            if (z) { mw_nlo = (u16)a; mw_nhi = (u16)z; }
            mw_xl[1] = mw_xl[0]; mw_xh[1] = mw_xh[0]; mw_xl[0] = mw_xh[0] = 0;
        }
    } else { mw_xn = 0; mw_xh[0] = mw_xh[1] = 0; }
    if (mw_npn) {                                           // T392
        bool c = false; for (u32 i = 0; i < l->n && !c; i++) c = l->r[i].vram == 2;
        if (c) mw_pq = 0; else mw_pq++;
        if (mw_learn && (c || mw_pq > 4)) { mw_learn = 0; for (u32 i = 0; i < 8; i++) mw_pb[i] |= mw_pr[i]; mw_plist(); }        // five pictures: an effect can be in every second one
        else if (!mw_learn && ++mw_pg >= 64) { mw_pg = 0; mw_new = 1; for (u32 i = 0; i < 8; i++) { mw_pb[i] = mw_pr[i] | mw_pr0[i]; mw_pr0[i] = mw_pr[i]; mw_pr[i] = 0; } mw_back(); }   // T394: only what still changes is compared (a game's menus use many colours, its race one)
        if (mw_pq > 90) mw_npn = 0;
    }
    if (!mw_nbn && mw_nhi <= mw_nlo && !mw_npn && !mw_want && !mw_new) mw_off(0);
}
MW_CODE mw_log *gba_mw_end(gba_t *g)                        // line 160: the list of this picture (NULL: the memories as they are now)
{
    (void)g;
    mw_log *l = &gba_mw[gba_mw_w]; bool ok = mw_ok; mw_ok = 0;
    if (!ok) return NULL;
    mw_judge(l);
    if (!l->n) return NULL;
    mw_age = 0;
    if (mw_full || l->r[l->n - 1].line < MW_EARLY) { gba_mw_stat[2]++; if (++mw_bad > 30) mw_off(600); return NULL; }
    mw_bad = 0; gba_mw_stat[0]++; gba_mw_stat[1] += l->n;
    return l;
}
MW_CODE const u32 *gba_mw_start(u32 to) { for (u32 k = 0; k < mw_bn; k++) if (to >> 8 == mw_b[k]) return gba_mw_s + 256 * (k + 1) + (to & 255); return gba_mw_s; }
MW_ARM static void mw_vfold(gba_t *g) { for (u32 b = 0; b < 96; b++) if (!gba_vmark[b]) { gba_vmark[b] = 1; g->vram_dirty[b >> 5] |= 1u << (b & 31); } }
MW_CODE static void gba_mw_poll(gba_t *g)                   // on_poll: every 32 lines
{
    u32 v = g->vcount;
    if (!v) {
        mw_hunt = 0; mw_seen = 0; if (mw_see && (g->frames & 1) && !--mw_see) gba_pw &= ~0x400u; mw_plk = 0; memset(mw_pa, 0, sizeof mw_pa); if (mw_pw) mw_pw--;
        for (u32 k = 0; k < 2; k++) if (mw_rs[k]) mw_rs[k]--;
        if (mw_rest) { mw_rest--; return; }
        if (g->frames % (gba_pw & MW_ON ? 16 : IO16(g, 4) & 0x30 ? 7 : 61)) return;
        mw_hunt = 1; memcpy(mw_h, g->oam, 1024); mw_vfold(g);
        for (u32 w = 0; w < 3; w++) { mw_hacc[w] = g->vram_dirty[w]; g->vram_dirty[w] = 0; }
        for (u32 k = 0; k < mw_hn; k++) memcpy(mw_h + 256 * (k + 1), g->vram + 1024 * mw_hb[k], 1024);
        return;
    }
    if (v != 160 || !mw_hunt) return;
    mw_hunt = 0; mw_vfold(g);
    const u32 *o = (const u32 *)(const void *)g->oam; u32 lo = 256, hi = 0, in[3], n = 0; bool on = false;
    for (u32 i = 0; i < 256; i += 2) if ((o[i] ^ mw_h[i]) | (o[i + 1] ^ mw_h[i + 1])) { if (lo == 256) lo = i; hi = i + 2; }
    if (hi && !mw_rs[0]) { if (!(gba_pw & MW_ON) && !mw_nbn) { mw_nlo = 256; mw_nhi = 0; } if (lo < mw_nlo) mw_nlo = (u16)lo; if (hi > mw_nhi) mw_nhi = (u16)hi; on = true; }
    for (u32 w = 0; w < 3; w++) { in[w] = g->vram_dirty[w]; g->vram_dirty[w] |= mw_hacc[w]; n += (u32)__builtin_popcount(in[w]); }
    if (n && n <= MW_BLK && !mw_rs[1] && (IO16(g, 0) & 7) < 3) {
        for (u32 k = 0; k < mw_hn; k++) {                    // written inside the last looked at picture too: is it another content at the end?
            u32 b = mw_hb[k], q = 0;
            if (!memcmp(mw_h + 256 * (k + 1), g->vram + 1024 * b, 1024)) continue;
            while (q < mw_nbn && mw_nb[q] != b) q++;
            if (q < mw_nbn) continue;
            if (mw_nbn == MW_BLK) mw_nbn = 0;
            mw_nb[mw_nbn++] = (u8)b; on = true;
        }
        mw_hn = 0;
        for (u32 b = 0; b < 96; b++) if (in[b >> 5] >> (b & 31) & 1) mw_hb[mw_hn++] = (u8)b;
    } else mw_hn = 0;
    if (on) { gba_mw_stat[3]++; if (!(gba_pw & MW_ON)) { gba_pw |= MW_ON; mw_ok = 0; mw_age = 0; } }
}
MW_CODE static void mw_reset(void) { mw_xn = 0; mw_xh[0] = mw_xh[1] = 0; mw_pn = mw_npn = mw_pq = mw_pw = 0; mw_plk = mw_learn = mw_want = mw_new = mw_see = mw_seen = mw_drop = 0; memset(mw_pb, 0, sizeof mw_pb); memset(mw_pa, 0, sizeof mw_pa); memset(mw_pr, 0, sizeof mw_pr); memset(mw_pr0, 0, sizeof mw_pr0); mw_pg = 0; mw_nlo = 256; mw_nhi = 0; mw_nbn = mw_bn = mw_hn = mw_ok = mw_hunt = mw_bad = 0; mw_age = mw_rest = 0; memset(mw_pl, 0, sizeof mw_pl); memset(mw_rs, 0, sizeof mw_rs); memset(mw_sc, 0, sizeof mw_sc); memset(mw_ag, 0, sizeof mw_ag); memset(mw_ls, 0, sizeof mw_ls); memset(mw_cn, 0, sizeof mw_cn); gba_mw_w = 2; gba_mw_new = 1; memset(mw_acc, 0, sizeof mw_acc); memset(gba_mw_stat, 0, sizeof gba_mw_stat); }
#endif
