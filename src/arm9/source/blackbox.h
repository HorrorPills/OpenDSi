// T209: the ARM9 side of the black box (../common/odsi_shared.h). Part of crash.c. All in .late9: no other code moves.
#define BOX_FN __attribute__((noinline, section(".late9"), target("thumb"), optimize("Os")))
static uint32_t read_spsr_irq(void);
#define BOX_PAD 80
#define L9S(s) ({ static char x_[] __attribute__((section(".late9.d"))) = s; (const char *)x_; })   // texts here: the tables in .rodata stay in place
static void ret_words(volatile uint32_t *o, uint32_t sp, int n);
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
        box_state(); b[15] = tm_ms() / 1000;
        uint32_t sp = o[13] & ~3u;
        if ((sp >= 0x02000000u && sp <= 0x03000000u - 96) || (sp >= 0x0B000000u && sp <= 0x0B004000u - 96))   // as dump_stack
            { if (isDSiMode()) ret_words(b + 52, sp, 24); else for (int i = 0; i < 24; i++) b[52 + i] = ((uint32_t *)sp)[i]; }
    }
    DC_FlushRange((void *)(b + 8), 72 * 4);
}
// ---- T299: the main program waits for something that does not come ----
#include <nds/cothread_asm.h>
#include <nds/fifomessages.h>
#define TWL __attribute__((noinline, long_call, section(".twl.text")))
#define TWS(s) ({ static const char x_[] __attribute__((section(".twl.rodata"))) = s; (const char *)x_; })
#define BOX_WAIT 3u                                             // word 14: no fault; words 52-75 = return addresses of the main program, word 15 = seconds since the start
static uint32_t main_thr __attribute__((section(".twl.bss"))), card_n __attribute__((section(".twl.bss"))), card_beat __attribute__((section(".twl.bss"))), card_t __attribute__((section(".twl.bss")));
extern void *cothread_list;                                     // the library's list; at the start of the program only the main program is in it (cothread_get_current would move the library by 12 bytes)
TWL static void main_thr_set(void) { if (!main_thr) main_thr = (uint32_t)cothread_list; }
static void box_dead(void);
static inline void box_dead2(void) { box_dead(); }
TWL static bool is_ret(uint32_t w)                              // an address with a call in front of it
{
    if (!((w >= 0x02000100 && w < 0x02200000) || (w >= 0x01000008 && w < 0x01008000))) return false;
    if (w & 1) { const uint16_t *q = (const uint16_t *)(w - 1); return ((q[-2] & 0xF800) == 0xF000 && (q[-1] & 0xC000) == 0xC000) || (q[-1] & 0xFF80) == 0x4780; }
    if (w & 2) return false;
    uint32_t x = ((const uint32_t *)w)[-1];
    return (x & 0x0F000000) == 0x0B000000 || (x >> 25) == 0x7D || (x & 0x0FFFFFF0) == 0x012FFF30;
}
TWL static void ret_words(volatile uint32_t *o, uint32_t sp, int n)      // the return addresses above a stack pointer, up to the next 16 KB border
{
    int k = 0; const uint32_t *p = (const uint32_t *)(sp & ~3u);
    if ((sp >= 0x02000000 && sp < 0x03000000) || (sp >= 0x0B000000 && sp < 0x0B004000))
        for (int i = 0; i < 400 && k < n && (i == 0 || ((uint32_t)(p + i) & 0x3FFF)); i++) if (is_ret(p[i])) o[k++] = p[i];
    while (k < n) o[k++] = 0;
}
TWL static void ret_line(const char *cpu, const volatile uint32_t *t)
{
    char w[150]; int n = 0;
    for (int i = 0; i < 16; i++) n += snprintf(w + n, sizeof(w) - n, TWS("%08lx "), (unsigned long)t[i]);
    CRASHLOG(TWS("STACK"), TWS("cpu=%s kind=return_addresses words=%s"), cpu, w);
}
TWL static void ret_log(uint32_t sp) { uint32_t t[16]; if (!isDSiMode()) return; ret_words(t, sp, 16); ret_line(TWS("ARM9"), t); }      // after the raw words: a report takes the last STACK line
#define BOX_A7 4u
TWL static void box_fault_log(const uint32_t *t)                // the next start: a fault that could not reach CRASH.LOG, as lines that a report understands
{
    const char *txt = (const char *)t, *cpu = t[14] == BOX_A7 ? TWS("ARM7") : TWS("ARM9"); const uint32_t *r = t + 16; char w[230]; int n = 0;
    CRASHLOG(TWS("CONTEXT"), TWS("build=%s ver=%s rom=%s"), odsi_build, ODSI_VERSION, txt[336] ? txt + 336 : TWS("-"));
    if (!t[14]) { CRASHLOG(TWS("HANG"), TWS("cpu=ARM9 kind=dead pc=%08lx stage=%s beat=%lu sd_busy=%lu"), (unsigned long)t[9], txt + 320, (unsigned long)t[8], (unsigned long)t[13]); return; }
    uint32_t mode = r[16] & 0x1F, back = mode == 0x1B ? (r[17] & 0x20 ? 2 : 4) : 8;
    CRASHLOG(TWS("EXCEPTION"), TWS("cpu=%s kind=%s pc=%08lx thumb=%d stage=%s ran=%lu faults=%lu sd_busy=%lu"), cpu, mode == 0x1B ? TWS("UNDEFINED_INSTRUCTION") : mode == 0x17 ? TWS("ABORT") : TWS("UNKNOWN_EXCEPTION"),
             (unsigned long)(r[15] - back), !!(r[17] & 0x20), txt + 320, (unsigned long)t[15], (unsigned long)t[14], (unsigned long)t[13]);
    static const char nm[17][5] __attribute__((section(".twl.rodata"))) = { "r0", "r1", "r2", "r3", "r4", "r5", "r6", "r7", "r8", "r9", "r10", "r11", "r12", "sp", "lr", "r15", "cpsr" };
    for (int i = 0; i < 17; i++) n += snprintf(w + n, sizeof(w) - n, TWS("%s=%08lx "), nm[i], (unsigned long)r[i]);
    CRASHLOG(TWS("REGS"), TWS("cpu=%s %s"), cpu, w);
    ret_line(cpu, t + 52);
}
TWL static void box_lost(void)                                  // after a crash in a card access: the file system is not usable, the ARM7 writes the black box and restarts
{
    volatile uint32_t *b = ODSI_BOX;
    if (!isDSiMode() || !b[1] || !b[14]) return;
    box_dead2();
    REG_IME = 0; for (;;) { }
}
TWL static bool card_works(void)                                // watchdog IRQ, no beat since the last one: did the card finish a command in this time? For 30 s at most
{
    if (!isDSiMode()) return false;
    DC_InvalidateRange((void *)ODSI_A7DIAG, 32);
    uint32_t n = ODSI_A7DIAG->sd_out;
    if (card_beat != crash_main_beat) { card_beat = crash_main_beat; card_t = 0; }
    if (n == card_n || ++card_t > 30 * 4) return false;
    card_n = n;
    return true;
}
__attribute__((noinline, target("arm"), section(".twl.text"))) static void usr_regs(uint32_t *u)      // IRQ mode: sp and lr of the program
{
    uint32_t c, x, y;
    asm volatile("mrs %0, cpsr\n orr %1, %0, #0x1F\n msr cpsr_c, %1\n mov %1, sp\n mov %2, lr\n msr cpsr_c, %0" : "=&r"(c), "=&r"(x), "=&r"(y));
    u[0] = x; u[1] = y;
}
TWL static bool main_waits(void)                                // watchdog IRQ, at a freeze: the ARM7 writes the box and restarts. false: not possible, the old way
{
    volatile uint32_t *b = ODSI_BOX; const uint8_t *m = (const uint8_t *)main_thr; int k = 0; const uint32_t *p;
    if (!m || !b[1] || b[14]) return false;
    if (m[COTHREAD_INFO_FLAGS_WAIT_OFFSET] & COTHREAD_WAITING) p = (const uint32_t *)(*(const uint32_t *)m & 0x7FFFFFFC);
    else if (card_t) { uint32_t u[2]; usr_regs(u); p = (const uint32_t *)(u[0] & ~3u); b[52] = b[9]; b[53] = u[1]; k = 2; }     // it runs, between two card commands: no report through the file system
    else return false;
    if ((uint32_t)p < 0x02000000 || (uint32_t)p >= 0x02FFF000) return false;
    for (int i = 0; i < 400 && k < 24 && (i == 0 || ((uint32_t)(p + i) & 0x3FFF)); i++) if (is_ret(p[i])) b[52 + k++] = p[i];
    while (k < 24) b[52 + k++] = 0;
    box_state(); b[14] = BOX_WAIT; b[15] = tm_ms() / 1000;
    DC_FlushRange((void *)(b + 8), 72 * 4);
    box_dead();
    REG_IME = 0;                                               // stand still: from here on the card belongs to the ARM7
    for (;;) { }
}
TWL static void box_wait_log(const uint32_t *t)                 // the next start
{
    const char *txt = (const char *)t; char w[150]; int n = 0;
    CRASHLOG(TWS("CONTEXT"), TWS("build=%s ver=%s rom=%s"), odsi_build, ODSI_VERSION, txt[336] ? txt + 336 : TWS("-"));
    CRASHLOG(TWS("HANG"), TWS("cpu=ARM9 kind=wait pc=%08lx stage=%s beat=%lu ran=%lu sd_busy=%lu"), (unsigned long)t[52], txt + 320, (unsigned long)t[8], (unsigned long)t[15], (unsigned long)t[13]);
    for (int i = 0; i < 16; i++) n += snprintf(w + n, sizeof(w) - n, TWS("%08lx "), (unsigned long)t[52 + i]);
    CRASHLOG(TWS("STACK"), TWS("cpu=ARM9 kind=return_addresses words=%s"), w);
}
TWL static bool wait_test(const char *l)                        // CRASH idle, CRASH longsd N, CRASH busy, CRASH arm7irq
{
    if (!strcmp(l, TWS("CRASH busy"))) { crash_stage = TWS("busy_test"); tm_fs_busy = true; __builtin_trap(); }
    if (!strcmp(l, TWS("CRASH arm7irq"))) { fifoSendValue32(ODSI_FIFO, ODSI_CMD_CRASHTEST); fifoSendValue32(ODSI_FIFO, ODSI_CMD_CRASHTEST); return true; }
    if (!strcmp(l, TWS("CRASH idle"))) { crash_stage = TWS("hang_test_idle"); for (;;) cothread_yield_irq(IRQ_CARD); }
    if (strncmp(l, TWS("CRASH longsd "), 13)) return false;
    uint32_t t0 = tm_ms(), k = 0, *t = (uint32_t *)(ODSI_MBOX_ADDR + ODSI_BOX_OFFSET + 512);     // single sectors, past the file system
    crash_stage = TWS("long_sd_test"); fifoSendValue32(FIFO_PM, PM_REQ_SLEEP_DISABLE);
    while (tm_ms() - t0 < (uint32_t)atoi(l + 13) * 1000) get_io_dsisd()->readSectors(k++ % 4096, 1, t);
    BOOTLOG(TWS("LONGSD"), TWS("reads=%lu ms=%lu"), (unsigned long)k, (unsigned long)(tm_ms() - t0));
    fifoSendValue32(FIFO_PM, PM_REQ_SLEEP_ENABLE); crash_stage = TWS("menu"); return true;
}
BOX_FN static void box_dead(void) { ODSI_WD7->armed = ODSI_WD7_MAGIC; ODSI_WD7->pad[0] = ODSI_WD7_DEAD; DC_FlushRange((void *)ODSI_WD7, 32); }
static bool ar_lost __attribute__((section(".late9.d")));
BOX_FN static void ar_begin(void) { ar_lost = tm_fs_busy; if (tm_sd_ok && !ar_lost) CRASHLOG("AUTO_REBOOT", "after_s=%d", AUTO_REBOOT_S); }     // (in a card access a log line can wait for ever)
BOX_FN static void ar_end(void) { if (ar_lost && isDSiMode()) box_lost(); }
BOX_FN static void stack_log(uint32_t sp, const char *w) { CRASHLOG("STACK", "cpu=ARM9 sp=%08lx words=%s", (unsigned long)sp, w); if (isDSiMode()) ret_log(sp); }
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
    if (ok && t[0] == ODSI_BOX_MAGIC && t[3] == 1 && t[14] == BOX_WAIT) { t[83] &= 0xFFFFFF; t[95] &= 0xFFFFFF; box_wait_log(t); }
    else if (ok && t[0] == ODSI_BOX_MAGIC && t[3] == 1) {
        char w[230]; const char *txt = (const char *)t; t[83] &= 0xFFFFFF; t[95] &= 0xFFFFFF;
        CRASHLOG(L9S("BLACKBOX"), L9S("faults=%lu stage=%s rom=%s sd_busy=%lu beat=%lx tick_pc=%08lx tick_spsr=%08lx"), (unsigned long)t[14], txt + 320, txt + 336,
                 (unsigned long)t[13], (unsigned long)t[8], (unsigned long)t[9], (unsigned long)t[10]);
        for (uint32_t k = 0; k < 2 && k < t[14] && t[14] < 3; k++) {
            int n = 0; for (int i = 0; i < 18; i++) n += snprintf(w + n, sizeof(w) - n, L9S("%08lx "), (unsigned long)t[(k ? 34 : 16) + i]);
            CRASHLOG(L9S("BLACKBOX_REGS"), L9S("fault=%lu r0-r15 cpsr spsr = %s"), (unsigned long)k + 1, w);
        }
        int n = 0; for (int i = 0; i < 24; i++) n += snprintf(w + n, sizeof(w) - n, L9S("%08lx "), (unsigned long)t[52 + i]);
        if (t[14]) CRASHLOG(L9S("BLACKBOX_STACK"), L9S("%s"), w);
        CRASHLOG(L9S("BLACKBOX_ARM7"), L9S("vbl=%lx fifo=%lx sd_in=%lx sd_out=%lx sd_last=%lx main=%lx ime_ie=%08lx"), (unsigned long)t[96], (unsigned long)t[97],
                 (unsigned long)t[98], (unsigned long)t[99], (unsigned long)t[100], (unsigned long)t[101], (unsigned long)t[102]);
        box_fault_log(t);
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
__attribute__((used, naked, noinline, target("thumb"), section(".late9"))) void late_pad(void) { asm(".space 164"); }   // the test below went to the cold area: the code behind stays
TWL void sd_lose_test(uint32_t n)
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
    if (wait_test(line)) return true;
    if (!strcmp(line, L9S("CRASH nested"))) { crash_test_nested(); return true; }
    if (strncmp(line, L9S("SDLOSE "), 7)) return false;
    sd_lose_test((uint32_t)atoi(line + 7));
    return true;
}
// Keeps the code behind crash.c and main.c where it was (cache layout; src/tools/tas/work/symdiff.py).
__attribute__((used, naked, noinline, target("thumb"), section(".text.box_pad"))) void box_pad(void) { asm(".space %c0" :: "i"(BOX_PAD)); }
BOX_FN void box_pad_ref(void) { asm volatile("" :: "r"(box_pad)); }
