// Mac probe only (built with -DGBA_CACHESIM): a model of the DSi ARM9 data
// cache fed with the GBA program's own memory accesses (interpreter helpers).
// Several configurations at once; host-side data (core state, tables,
// translated-code literals) is not modelled, so the counts are a lower bound.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef unsigned int u32;
int gba_csim_on;
unsigned long long gba_csim_evfull, gba_csim_sync, gba_csim_kind[8];
#define NCFG 6
static const struct { const char *name; u32 kb, ways; u32 skip_iwram, skip_ewram; } cfg[NCFG] = {
    { "4k_4way", 4, 4, 0, 0 }, { "8k_4way", 8, 4, 0, 0 }, { "16k_4way", 16, 4, 0, 0 },
    { "4k_iwram_fast", 4, 4, 1, 0 }, { "4k_iw_ew_fast", 4, 4, 1, 1 }, { "32k_4way", 32, 4, 0, 0 },
};
static u32 tags[NCFG][1024][4], rr[NCFG][1024];
static unsigned long long acc[NCFG][16][4];   // region: reads, read misses, writes, write misses
static unsigned long long iohist[2][0x200];
void gba_cachesim(u32 a, int w)
{
    if (!gba_csim_on) return;
    u32 reg = (a >> 24) & 15, line = a >> 5;
    if (reg == 4 && (a & 0xFFFFFF) < 0x400) iohist[w][(a & 0x3FF) >> 1]++;
    if (reg == 2) line = 0x02000000u >> 5 | ((a & 0x3FFFF) >> 5);
    if (reg == 3) line = 0x03000000u >> 5 | ((a & 0x7FFF) >> 5);
    for (int c = 0; c < NCFG; c++) {
        acc[c][reg][w * 2]++;
        if ((reg == 3 && cfg[c].skip_iwram) || (reg == 2 && cfg[c].skip_ewram)) continue;
        if (reg == 4 || reg == 5 || reg == 6 || reg == 7) continue;      // I/O, palette, VRAM, OAM: other paths
        u32 sets = cfg[c].kb * 1024 / 32 / cfg[c].ways, set = line % sets, tag = line + 1;
        u32 *t = tags[c][set];
        int hit = 0;
        for (u32 k = 0; k < cfg[c].ways; k++) if (t[k] == tag) { hit = 1; break; }
        if (hit) continue;
        acc[c][reg][w * 2 + 1]++;
        if (!w) { t[rr[c][set]] = tag; rr[c][set] = (rr[c][set] + 1) % cfg[c].ways; }   // read-allocate only
    }
}
void gba_cachesim_report(u32 frames)
{
    printf("EVSTAT syncs/frame=%llu event_dist_full/frame=%llu (whole run) at_hblank_start=%llu at_line_start=%llu other_event=%llu other_sync=%llu\n", gba_csim_sync / frames, gba_csim_evfull / frames,
           gba_csim_kind[0] / frames, gba_csim_kind[1] / frames, gba_csim_kind[2] / frames, gba_csim_kind[3] / frames);
    for (int w = 0; w < 2; w++) {
        printf("IOHIST %s per 100 frames:", w ? "writes" : "reads");
        for (int i = 0; i < 0x200; i++) if (iohist[w][i] * 100 / frames) printf(" %03x:%llu", i * 2, iohist[w][i] * 100 / frames);
        printf("\n");
    }
    for (int c = 0; c < NCFG; c++) {
        unsigned long long rm = 0, wm = 0, r = 0, wr = 0;
        printf("CSIM %-14s", cfg[c].name);
        for (int reg = 0; reg < 16; reg++) {
            rm += acc[c][reg][1]; wm += acc[c][reg][3]; r += acc[c][reg][0]; wr += acc[c][reg][2];
            if (acc[c][reg][1] + acc[c][reg][3])
                printf(" r%X:rm=%llu,wm=%llu", reg, acc[c][reg][1] / frames, acc[c][reg][3] / frames);
        }
        printf(" | per frame: reads=%llu rmiss=%llu writes=%llu wmiss=%llu\n", r / frames, rm / frames, wr / frames, wm / frames);
    }
}

// I-cache model of translated code: every 32-byte GBA code chunk gets host
// code space in first-execution order (like the arena), E host bytes per GBA
// byte (ICSIM_ET / ICSIM_EA, x10). 8 KB / 16 KB / 32 KB, 4-way, 32-byte lines.
static u32 *chunk_host;                 // GBA chunk -> host offset + 1
static u32 host_top;
static u32 itags[3][256][4], irr[3][256];
static unsigned long long imiss[3], ifetch, iins[2];
static const u32 ikb[3] = { 8, 16, 32 };
static u32 et = 80, ea = 35;
void gba_icsim(u32 pc, int thumb)
{
    if (!gba_csim_on) return;
    if (!chunk_host) {
        chunk_host = calloc(1u << 23, 4);
        if (getenv("ICSIM_ET")) et = atoi(getenv("ICSIM_ET"));
        if (getenv("ICSIM_EA")) ea = atoi(getenv("ICSIM_EA"));
    }
    u32 key = ((pc >> 24) & 15) << 19 | ((pc & 0xFFFFFF) >> 5);
    u32 e = thumb ? et : ea;
    if (!chunk_host[key]) { chunk_host[key] = host_top + 1; host_top += 32 * e / 10 + 32; }
    u32 isz = thumb ? 2 : 4;
    u32 lo = chunk_host[key] - 1 + (pc & 31) * e / 10, hi = lo + isz * e / 10;
    iins[thumb]++;
    for (u32 l = lo >> 5; l <= (hi - 1) >> 5; l++) {
        ifetch++;
        for (int c = 0; c < 3; c++) {
            u32 sets = ikb[c] * 1024 / 32 / 4, set = l % sets, tag = l + 1, *t = itags[c][set];
            if (t[0] == tag || t[1] == tag || t[2] == tag || t[3] == tag) continue;
            imiss[c]++;
            t[irr[c][set]] = tag; irr[c][set] = (irr[c][set] + 1) & 3;
        }
    }
}
void gba_icsim_report(u32 frames)
{
    if (!chunk_host) return;
    printf("ICSIM ET=%u EA=%u host_code_kb=%u insns/frame thumb=%llu arm=%llu lines/frame=%llu miss/frame 8k=%llu 16k=%llu 32k=%llu\n",
           et, ea, host_top / 1024, iins[1] / frames, iins[0] / frames, ifetch / frames, imiss[0] / frames, imiss[1] / frames, imiss[2] / frames);
}
