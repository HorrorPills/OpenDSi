// T209: the ARM9 side of the black box (../common/odsi_shared.h). Part of crash.c. All in .late9: no other code moves.
#define BOX_FN __attribute__((noinline, section(".late9"), target("thumb"), optimize("Os")))
static uint32_t read_spsr_irq(void);
#define BOX_PAD 52
#define L9S(s) ({ static char x_[] __attribute__((section(".late9.d"))) = s; (const char *)x_; })   // texts here: the tables in .rodata stay in place
#define BOX_FILE L9S("/OpenDSi/logs/BLACKBOX.BIN")
extern char crash_rom[256];
extern uint32_t file_sector0(FILE *f);                          // nds_loader.c
static bool box_test __attribute__((section(".late9.d"))), box_ready __attribute__((section(".late9.d")));
BOX_FN static void box_clear(void)                              // first start only: crash_init runs again when a DS game does not start
{
    if (box_ready) return;
    box_ready = true;
    memset((void *)ODSI_BOX, 0, 1024); DC_FlushRange((void *)ODSI_BOX, 1024);
    ODSI_WD7->pad[0] = 0; DC_FlushRange((void *)ODSI_WD7, 32);
}
BOX_FN static void box_state(void)
{
    volatile uint32_t *b = ODSI_BOX;
    b[8] = crash_main_beat; b[11] = (uint32_t)(uintptr_t)crash_stage; b[12] = (uint32_t)(uintptr_t)crash_rom; b[13] = tm_fs_busy;
    DC_FlushRange(crash_rom, sizeof(crash_rom));
}
BOX_FN static void box_tick(void)                               // watchdog IRQ, 4 Hz: where the program was
{
    volatile uint32_t *b = ODSI_BOX;
    if (!b[1] || b[14]) return;                                 // no file, or a fault is in it already
    b[9] = *(volatile uint32_t *)((uintptr_t)__sp_irq - 4) - 4; b[10] = read_spsr_irq();
    box_state(); DC_FlushRange((void *)(b + 8), 32);
}
BOX_FN static void box_fault(void)
{
    volatile uint32_t *b = ODSI_BOX; uint32_t n = b[14], *o = (uint32_t *)b + (n ? 34 : 16);
    if (n > 1) return;
    b[14] = n + 1;
    for (int i = 0; i < 16; i++) o[i] = (uint32_t)exceptionRegisters[i];
    o[16] = getCPSR(); o[17] = BIOS9_SPSR;
    if (!n) {
        box_state();
        uint32_t sp = o[13] & ~3u;
        if ((sp >= 0x02000000u && sp <= 0x03000000u - 96) || (sp >= 0x0B000000u && sp <= 0x0B004000u - 96))   // as dump_stack
            for (int i = 0; i < 24; i++) b[52 + i] = ((uint32_t *)sp)[i];
    }
    DC_FlushRange((void *)(b + 8), 72 * 4);
}
BOX_FN static void box_dead(void) { ODSI_WD7->armed = ODSI_WD7_MAGIC; ODSI_WD7->pad[0] = ODSI_WD7_DEAD; DC_FlushRange((void *)ODSI_WD7, 32); }
// After the SD start: report the box of the last session, clear it, tell the ARM7 its sector.
BOX_FN static void box_start(void)
{
    uint32_t *t = (uint32_t *)(ODSI_MBOX_ADDR + ODSI_BOX_OFFSET + 512);   // (the ARM7 uses it only when the ARM9 is dead)
    if (!isDSiMode() || !tm_sd_ok || !get_io_dsisd()) return;   // no raw SD driver (flashcard, simulator): no box
    FILE *f = fopen(BOX_FILE, L9S("rb+"));
    if (!f) {
        memset(t, 0, 512); f = fopen(BOX_FILE, L9S("wb"));
        if (f) { fwrite(t, 1, 512, f); fclose(f); }
        f = fopen(BOX_FILE, L9S("rb+"));
    }
    if (!f) return;
    bool ok = fread(t, 1, 512, f) == 512; uint32_t s = ok ? file_sector0(f) : 0;
    if (ok && t[0] == ODSI_BOX_MAGIC && t[3] == 1) {
        char w[230]; const char *txt = (const char *)t; t[83] &= 0xFFFFFF; t[95] &= 0xFFFFFF;
        CRASHLOG(L9S("BLACKBOX"), L9S("faults=%lu stage=%s rom=%s sd_busy=%lu beat=%lx tick_pc=%08lx tick_spsr=%08lx"), (unsigned long)t[14], txt + 320, txt + 336,
                 (unsigned long)t[13], (unsigned long)t[8], (unsigned long)t[9], (unsigned long)t[10]);
        for (uint32_t k = 0; k < 2 && k < t[14]; k++) {
            int n = 0; for (int i = 0; i < 18; i++) n += snprintf(w + n, sizeof(w) - n, L9S("%08lx "), (unsigned long)t[(k ? 34 : 16) + i]);
            CRASHLOG(L9S("BLACKBOX_REGS"), L9S("fault=%lu r0-r15 cpsr spsr = %s"), (unsigned long)k + 1, w);
        }
        int n = 0; for (int i = 0; i < 24; i++) n += snprintf(w + n, sizeof(w) - n, L9S("%08lx "), (unsigned long)t[52 + i]);
        if (t[14]) CRASHLOG(L9S("BLACKBOX_STACK"), L9S("%s"), w);
        CRASHLOG(L9S("BLACKBOX_ARM7"), L9S("vbl=%lx fifo=%lx sd_in=%lx sd_out=%lx sd_last=%lx main=%lx ime_ie=%08lx"), (unsigned long)t[96], (unsigned long)t[97],
                 (unsigned long)t[98], (unsigned long)t[99], (unsigned long)t[100], (unsigned long)t[101], (unsigned long)t[102]);
    }
    if (s && (t[0] != ODSI_BOX_MAGIC || t[1] != s || t[3])) {   // new or used: a clean one
        memset(t, 0, 512); t[0] = ODSI_BOX_MAGIC; t[1] = s; t[2] = ~s;
        if (fseek(f, 0, SEEK_SET) || fwrite(t, 1, 512, f) != 512) s = 0;
    }
    if (fclose(f)) s = 0;
    if (!s || !get_io_dsisd()->readSectors(s, 1, t) || t[0] != ODSI_BOX_MAGIC || t[1] != s || t[2] != ~s || t[3]) return;   // the sector itself
    volatile uint32_t *b = ODSI_BOX;
    b[0] = ODSI_BOX_MAGIC; b[2] = ~s; b[1] = s;
    DC_FlushRange((void *)b, 32);
}
BOX_FN void crash_box_init(void) { box_start(); if (isDSiMode()) DC_FlushRange((void *)(ODSI_MBOX_ADDR + ODSI_BOX_OFFSET + 512), 512); }
BOX_FN void crash_test_nested(void) { box_test = true; __builtin_trap(); }   // a fault whose handler faults
// T210: the SD driver of the ARM7 (arm7/source/tmio.twl.c) counts time limits and repeats in words 104-110: a log line when they changed.
BOX_FN void sd_note(void)
{
    static uint32_t last __attribute__((section(".late9.d"))) = 0;
    if (!isDSiMode()) return;
    volatile uint32_t *b = ODSI_BOX + 104;
    DC_InvalidateRange((void *)b, 32);
    uint32_t n = b[0] + b[4] + b[5];
    if (n == last) return;
    last = n;
    CRASHLOG(L9S("SD_RETRY"), L9S("limits=%lu cmd=%04lx arg=%08lx ok=%lu failed=%lu late_events=%lu stage=%s"), (unsigned long)b[0], (unsigned long)b[1],
             (unsigned long)b[2], (unsigned long)b[4], (unsigned long)b[5], (unsigned long)b[6], (const char *)crash_stage);
}
// Autorun SDLOSE n: the n-th "data end" is lost while a file of 256 KB is written and read back. n = 0: the same without a loss.
BOX_FN void sd_lose_test(uint32_t n)
{
    volatile uint32_t *b = ODSI_BOX + 104;
    uint8_t *p = malloc(32768); uint32_t bad = 0, t0 = tm_ms(), wr;
    const char *path = L9S("/OpenDSi/logs/SDTEST.BIN");
    if (!p) return;
    DC_FlushRange((void *)b, 32); b[3] = n; DC_FlushRange((void *)b, 32);
    FILE *f = fopen(path, L9S("wb"));
    for (int k = 0; f && k < 8; k++) { for (int i = 0; i < 32768; i++) p[i] = (uint8_t)(i * 7 + (i >> 8) + k); if (fwrite(p, 1, 32768, f) != 32768) bad |= 1; crash_main_beat++; }
    if (!f || fclose(f)) bad |= 2;
    wr = tm_ms() - t0; t0 = tm_ms();
    f = fopen(path, L9S("rb"));
    for (int k = 0; f && k < 8; k++) { if (fread(p, 1, 32768, f) != 32768) bad |= 4; for (int i = 0; i < 32768; i++) if (p[i] != (uint8_t)(i * 7 + (i >> 8) + k)) { bad |= 8; break; } crash_main_beat++; }
    if (f) fclose(f); else bad |= 16;
    remove(path); free(p);
    DC_InvalidateRange((void *)b, 32);
    CRASHLOG(L9S("SDLOSE"), L9S("n=%lu left=%lu bad=%lx write_ms=%lu read_ms=%lu limits=%lu ok=%lu failed=%lu late_events=%lu idle_wait=%lx"), (unsigned long)n, (unsigned long)b[3],
             (unsigned long)bad, (unsigned long)wr, (unsigned long)(tm_ms() - t0), (unsigned long)b[0], (unsigned long)b[4], (unsigned long)b[5], (unsigned long)b[6], (unsigned long)b[7]);
}
BOX_FN bool box_cmd(const char *line)                            // autorun words of this file
{
    if (!strcmp(line, L9S("CRASH nested"))) { crash_test_nested(); return true; }
    if (strncmp(line, L9S("SDLOSE "), 7)) return false;
    sd_lose_test((uint32_t)atoi(line + 7));
    return true;
}
// Keeps the code behind crash.c and main.c where it was (cache layout; src/tools/tas/work/symdiff.py).
__attribute__((used, naked, noinline, target("thumb"), section(".text.box_pad"))) void box_pad(void) { asm(".space %c0" :: "i"(BOX_PAD)); }
BOX_FN void box_pad_ref(void) { asm volatile("" :: "r"(box_pad)); }
