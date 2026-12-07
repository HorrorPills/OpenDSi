// Translate one block of a running game and write the emitted ARM words
// (stubs first, then the block) for disassembly: see dump.sh.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "gba.h"
void xld_dump(gba_t *g, u32 key, const char *path);
static u32 want, regs[16], got; static gba_t *G;
static void on_insn(void *ctx, u32 pc, u32 op, u32 cpsr)
{
    (void)ctx; (void)op; (void)cpsr;
    if (pc == want && !got && G->frames >= 600) { memcpy(regs, G->r, sizeof(regs)); got = 1; }
}
int main(int argc, char **argv)
{
    FILE *f = fopen(argv[1], "rb"); fseek(f, 0, SEEK_END); long size = ftell(f); fseek(f, 0, SEEK_SET);
    static gba_t g; memset(&g, 0, sizeof(g)); G = &g;
    g.rom = malloc(size); fread(g.rom, 1, size, f); fclose(f); g.rom_size = (u32)size;
    gba_mem_alloc(&g); memset(g.sram, 0xFF, GBA_SRAM_SIZE); g.save_type = GBA_SAVE_FLASH128;
    want = (u32)strtoul(argv[3], NULL, 16);
    g.on_insn = on_insn;
    gba_reset(&g);
    gba_run(&g, (u32)atoi(argv[2]), 4000000000ull);
    g.on_insn = NULL;
    printf("reached=%u frames=%llu\n", got, (unsigned long long)g.frames);
    if (got) memcpy(g.r, regs, sizeof(regs));
    printf("r0-r12: "); for (int i = 0; i < 15; i++) printf("%08x ", g.r[i]); printf("\n");
    xld_dump(&g, want, argv[4]);
    return 0;
}
