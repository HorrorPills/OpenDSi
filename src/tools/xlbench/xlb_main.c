// Host benchmark of the block translator: collects the Thumb branch targets
// of a FireRed run (host core), then translates them all and times it.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "gba.h"
double xlb_bench(gba_t *g, const u32 *keys, int n, int reps);
void xlb_coverage(gba_t *g, const u32 *keys, int n);
void xlb_classify(gba_t *g, u32 lo, u32 hi);
static u32 *keys; static int nkeys, cap; static u32 prev_pc = 0xFFFFFFFF;
static u8 *seen;
static void on_insn(void *ctx, u32 pc, u32 op, u32 cpsr)
{
    (void)ctx; (void)op;
    if ((cpsr & 0x20) && pc != prev_pc + 2 && (pc >> 24) >= 8 && (pc >> 24) <= 9) {
        u32 o = (pc & 0x01FFFFFF) >> 1;
        if (!(seen[o >> 3] & (1 << (o & 7)))) {
            seen[o >> 3] |= 1 << (o & 7);
            if (nkeys == cap) { cap = cap ? cap * 2 : 4096; keys = realloc(keys, cap * 4); }
            keys[nkeys++] = pc | 1;
        }
    }
    prev_pc = pc;
}
int main(int argc, char **argv)
{
    FILE *f = fopen(argv[1], "rb"); fseek(f, 0, SEEK_END); long size = ftell(f); fseek(f, 0, SEEK_SET);
    static gba_t g; memset(&g, 0, sizeof(g));
    g.rom = malloc(size); fread(g.rom, 1, size, f); fclose(f); g.rom_size = (u32)size;
    gba_mem_alloc(&g); memset(g.sram, 0xFF, GBA_SRAM_SIZE); g.save_type = GBA_SAVE_FLASH128;
    seen = calloc(1, 4 << 20);
    if (getenv("XLB_CLASSIFY")) {                  // lo,hi (hex): untranslatable Thumb instructions
        u32 lo = (u32)strtoul(getenv("XLB_CLASSIFY"), NULL, 16), hi = (u32)strtoul(strchr(getenv("XLB_CLASSIFY"), ',') + 1, NULL, 16);
        gba_reset(&g); xlb_classify(&g, lo, hi); return 0;
    }
    g.on_insn = on_insn;
    gba_reset(&g);
    gba_run(&g, (u32)atoi(argv[2]), 4000000000ull);
    g.on_insn = NULL;
    printf("unique Thumb ROM branch targets: %d\n", nkeys);
    xlb_coverage(&g, keys, nkeys);
    xlb_bench(&g, keys, nkeys, argc > 3 ? atoi(argv[3]) : 3);
    return 0;
}
