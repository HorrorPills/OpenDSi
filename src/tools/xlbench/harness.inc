
// ---- host benchmark harness (appended to xlate_host.c by build.sh) ----
double xlb_bench(gba_t *g, const u32 *keys, int n, int reps)
{
    jita_init(g);
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    long ok = 0, recs = 0;
    for (int r = 0; r < reps; r++)
        for (int i = 0; i < n; i++) {
            ablock_t *b = &atab[hslot(keys[i])];
            memset(b, 0, sizeof(*b));
            b->key = keys[i];
            ensure_room();
            if (xtranslate(g, keys[i], b, false) && b->code) ok++;
        }
    clock_gettime(CLOCK_MONOTONIC, &t1);
    double us = (t1.tv_sec - t0.tv_sec) * 1e6 + (t1.tv_nsec - t0.tv_nsec) / 1e3;
    printf("translated %ld of %d x %d blocks, %.2f us per block, words used %u, recs %lu\n",
           ok, n, reps, us / (n * reps), aused, (unsigned long)jita_stats.recs);
    return us;
}

// Duplication: instructions translated over all blocks vs distinct addresses.
void xlb_coverage(gba_t *g, const u32 *keys, int n)
{
    tg = g;
    static u8 cov[1 << 24];                  // 2 bytes per bit: 32 MB ROM / 2 = 16 M halfwords -> 2 MB bitmap
    memset(cov, 0, sizeof(cov));
    long total = 0, uniq = 0;
    for (int i = 0; i < n; i++) {
        u32 start = keys[i] & ~1u;
        int nunits = rom_thumb(g, start, tsrc, AMAX + 1);
        if (!nunits) continue;
        memset(hmap, NOMAP, sizeof(hmap));
        for (int r = 0; r < 8; r++) hmap[r] = (u8)r;
        hmap[13] = 8; hmap[14] = 9;
        int nr = scan(g, start, true, true, tsrc, (u32)nunits, true);
        for (int k = 0; k < nr; k++)
            for (u32 u = 0; u < rec[k].n; u++) {
                u32 o = ((rec[k].pc + 2 * u) & 0x01FFFFFF) >> 1;
                total++;
                if (!(cov[o >> 3] & (1 << (o & 7)))) { cov[o >> 3] |= 1 << (o & 7); uniq++; }
            }
    }
    printf("coverage: %ld instructions translated in %d blocks, %ld distinct (duplication x%.2f)\n",
           total, n, uniq, uniq ? (double)total / uniq : 0);
}

// Untranslatable Thumb instructions in [lo, hi) (ROM), fixed mapping.
void xlb_classify(gba_t *g, u32 lo, u32 hi)
{
    tg = g;
    const u16 *src = (const u16 *)(g->rom + (lo - 0x08000000));
    memset(hmap, NOMAP, sizeof(hmap));
    for (int r = 0; r < 8; r++) hmap[r] = (u8)r;
    hmap[13] = 8; hmap[14] = 9;
    for (u32 i = 0; i < (hi - lo) / 2; i++) {
        rec_t r;
        int k = thumb_rec(src, (int)i, (int)((hi - lo) / 2), lo, true, &r, true);
        if (k == K_NO) printf("NO %08x %04x\n", lo + 2 * i, src[i]);
        if (k != K_NO && r.n == 2) i++;
    }
}

// gba_mem.c host builds call this probe hook (gbaprobe defines it)
void gba_dbg_slow(u32 s, u32 d, u32 count, bool word, int sctl, int dctl) { (void)s; (void)d; (void)count; (void)word; (void)sctl; (void)dctl; }
