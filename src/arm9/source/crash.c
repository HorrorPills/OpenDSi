// OpenDSi crash handler and watchdog. Clean-room code.
//
// ARM9 exceptions: libnds enterException() saves R0-R15 in
// exceptionRegisters[]. The ARM9 BIOS saves the crash-time CPSR (our "SPSR")
// at 0x02FFFD90 and the return address at 0x02FFFD98.
// ARM7 exceptions: the ARM7 handler writes a record into the mailbox.
// The watchdog (timer 2 IRQ, 4 Hz) checks the main-loop heartbeat and the
// ARM7 heartbeat and record.
#include <nds.h>
#include <nds/arm9/exceptions.h>
#include <nds/disc_io.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include "../../common/odsi_shared.h"
#include "crash.h"
#include "telemetry.h"

#define BIOS9_SPSR   (*(volatile uint32_t *)0x02FFFD90)
#define BIOS9_RETADR (*(volatile uint32_t *)0x02FFFD98)

#define WD_TIMER       2
#define WD_HZ          4
#define WD_HANG_TICKS  (3 * WD_HZ)   // 3 s without a main-loop beat

volatile uint32_t crash_main_beat = 0;
volatile const char *crash_stage = "init";
volatile bool crash_wd_pause = false;

static uint32_t wd_last_beat;
static uint32_t wd_same_count;
static uint32_t wd_last_arm7;
static uint32_t wd_arm7_same;
static bool wd_reported_hang;
static bool wd_reported_arm7;
static bool wd_enabled;


extern char __sp_irq[];

// SD access on DSi goes through the ARM7 FIFO. FIFO needs IRQs. Handlers
// call this before they write logs. It allows nested IRQs.
// After a crash or hang screen: wait, then restart the console. Unlaunch
// then starts boot.nds (OpenDSi). This allows tests without hands.
// The restart goes through ARM7 (I2C), so it needs a live ARM7 and IRQs.
#define AUTO_REBOOT_S 10
__attribute__((noinline, section(".late9"))) static void ar_begin(void), ar_end(void), stack_log(uint32_t, const char *);
static void crash_auto_reboot(void)
{
    setCPSR(getCPSR() & ~0x80u);
    REG_IME = 1;
    ar_begin();
    for (int s = AUTO_REBOOT_S; s > 0; s--) {
        printf("\x1b[22;0HRestart in %2d s.       ", s);
        for (int f = 0; f < 60; f++)
            swiWaitForVBlank();
    }
    printf("\x1b[22;0HRestart now.          ");
    ar_end();
    { extern void ui_restart_self(void); ui_restart_self(); }
    systemReboot();
    while (1)
        swiWaitForVBlank();
}

static void irqs_on_for_io(void)
{
    setCPSR(getCPSR() & ~0x80u);
    REG_IME = 1;
}

static const char *mode_name(uint32_t m)
{
    switch (m & 0x1F) {
    case 0x10: return "USR";
    case 0x11: return "FIQ";
    case 0x12: return "IRQ";
    case 0x13: return "SVC";
    case 0x17: return "ABT";
    case 0x1B: return "UND";
    case 0x1F: return "SYS";
    default: return "???";
    }
}

static void dump_stack(uint32_t sp, char *out, size_t outlen)
{
    size_t n = 0;
    out[0] = 0;
    // Only read the stack if SP points into RAM, DTCM, or WRAM.
    bool ok = (sp >= 0x02000000 && sp < 0x03000000) ||
              (sp >= 0x03000000 && sp < 0x03810000) ||
              (sp >= 0x0B000000 && sp < 0x0B004000);
    if (!ok || (sp & 3)) {
        snprintf(out, outlen, "unreadable");
        return;
    }
    for (int i = 0; i < 16 && n + 10 < outlen; i++)
        n += snprintf(out + n, outlen - n, "%08lx ", (unsigned long)((uint32_t *)sp)[i]);
}

// Words around a host address (translated code, stubs) for CRASH.LOG.
static void dump_words(uint32_t a, int n, char *out, size_t outlen)
{
    size_t k = 0;
    out[0] = 0;
    // Read through the original ITCM mapping even after the run ends.
    if (a - 0x01800000u < 0x8000u) a -= 0x00800000u;
    if (a - 0x01000000u < 0x8000u && n > (int)((0x01008000u - a) / 4))
        n = (int)((0x01008000u - a) / 4);
    bool ok = ((a >= 0x01000000 && a < 0x01008000) || (a >= 0x02000000 && a < 0x03000000)) && !(a & 3);
    if (!ok) { snprintf(out, outlen, "unreadable"); return; }
    for (int i = 0; i < n && k + 10 < outlen; i++)
        k += snprintf(out + k, outlen - k, "%08lx ", (unsigned long)((uint32_t *)a)[i]);
}

static volatile int exc_depth;

// The handler body runs on its own stack in main RAM: it writes files (FAT,
// printf), more than the small exception stack of libnds holds (2026-11-29:
// a FireRed crash record came twice, without its CODE line, and the restart
// never came: a stack overflow in the handler fits that).
static uint8_t crash_stack[16 * 1024] __attribute__((aligned(8)));
__attribute__((target("arm"), naked, noinline)) static void crash_on_stack(void (*fn)(void), void *top)
{
    asm volatile(
        "mov r2, sp\n"
        "mov sp, r1\n"
        "push {r2, lr}\n"
        "blx r0\n"
        "pop {r2, lr}\n"
        "mov sp, r2\n"
        "bx lr\n");
}
static void arm9_exception_body(void);
#ifndef ODSI_GIT
#define ODSI_GIT "none"
#endif
// Fixed size (16 B): a new commit id does not move other data (layout noise).
static const char odsi_build[16] = ODSI_GIT;
char crash_rom[256] __attribute__((section(".bzz")));      // T253: was 96: a long path lost its start, a report its game
// Which build and which game: written first, before any value that a broken
// stack can spoil (owner's week: crashes without a game name, 2026-12-20).
static void log_context(void)
{
    CRASHLOG("CONTEXT", "build=%s ver=%s rom=%s", odsi_build, ODSI_VERSION, crash_rom[0] ? crash_rom : "-");
}
#include "blackbox.h"
static void arm9_exception_handler(void)
{
    box_fault();
    if (exc_depth++) {                  // fault inside this handler: no logging, restart only
        REG_IME = 0;
        box_dead();
        while (1)
            ;                           // the ARM7 watchdog restarts the console (beat stops)
    }
    crash_on_stack(arm9_exception_body, crash_stack + sizeof(crash_stack));
}

static void arm9_exception_body(void)
{
    if (box_test) { box_test = false; __builtin_trap(); }
    uint32_t cpsr = getCPSR();
    uint32_t spsr = BIOS9_SPSR;
    uint32_t r[16];
    for (int i = 0; i < 16; i++)
        r[i] = (uint32_t)exceptionRegisters[i];

    const char *kind;
    uint32_t fault_pc;
    bool thumb = (spsr & 0x20) != 0;
    if ((cpsr & 0x1F) == 0x1B) {
        kind = "UNDEFINED_INSTRUCTION";
        fault_pc = r[15] - (thumb ? 2 : 4);
    } else if ((cpsr & 0x1F) == 0x17) {
        // ARM946E-S has no fault address register. We cannot split data
        // abort and prefetch abort with certainty. Use the MPU region of PC.
        int region = mpuRegionGet(r[15] - 4);
        if (region < 0 || !mpuRegionIsCode(region)) {
            kind = "PREFETCH_ABORT";
            fault_pc = r[15] - 4;
        } else {
            kind = "DATA_ABORT";
            fault_pc = r[15] - 8;
        }
    } else {
        kind = "UNKNOWN_EXCEPTION";
        fault_pc = r[15];
    }

    char stack[200];
    dump_stack(r[13], stack, sizeof(stack));

    // Screen first: the SD card may be busy or broken.
    consoleDemoInit(); setBrightness(3, 0);
    BG_PALETTE_SUB[0] = RGB15(8, 0, 0);
    printf("\x1b[2J*** OpenDSi CRASH (ARM9) ***\n%s\n", kind);
    printf("PC  %08lx  mode %s %s\n", (unsigned long)fault_pc, mode_name(spsr),
           thumb ? "THUMB" : "ARM");
    for (int i = 0; i < 16; i += 2)
        printf("R%-2d %08lx  R%-2d %08lx\n", i, (unsigned long)r[i], i + 1,
               (unsigned long)r[i + 1]);
    printf("CPSR %08lx SPSR %08lx\nstage: %s\n", (unsigned long)cpsr,
           (unsigned long)spsr, (const char *)crash_stage);

    if (tm_sd_ok && !tm_fs_busy) {
        irqs_on_for_io();
        log_context();
        CRASHLOG("EXCEPTION", "cpu=ARM9 kind=%s pc=%08lx thumb=%d stage=%s",
                 kind, (unsigned long)fault_pc, thumb, (const char *)crash_stage);
        CRASHLOG("REGS", "cpu=ARM9 r0=%08lx r1=%08lx r2=%08lx r3=%08lx r4=%08lx r5=%08lx "
                 "r6=%08lx r7=%08lx r8=%08lx r9=%08lx r10=%08lx r11=%08lx r12=%08lx "
                 "sp=%08lx lr=%08lx r15=%08lx cpsr=%08lx spsr=%08lx",
                 (unsigned long)r[0], (unsigned long)r[1], (unsigned long)r[2],
                 (unsigned long)r[3], (unsigned long)r[4], (unsigned long)r[5],
                 (unsigned long)r[6], (unsigned long)r[7], (unsigned long)r[8],
                 (unsigned long)r[9], (unsigned long)r[10], (unsigned long)r[11],
                 (unsigned long)r[12], (unsigned long)r[13], (unsigned long)r[14],
                 (unsigned long)r[15], (unsigned long)cpsr, (unsigned long)spsr);
        stack_log(r[13], stack);
        {   // translated code: the code at the fault, and the stub a 'bl' just before it called
            char w[200];
            dump_words((fault_pc - 16) & ~3u, 8, w, sizeof(w));
            CRASHLOG("CODE", "cpu=ARM9 at=%08lx words=%s", (unsigned long)((fault_pc - 16) & ~3u), w);
            uint32_t la = (r[14] - 4) & ~3u;
            if (la >= 0x02000000 && la < 0x03000000) {
                uint32_t bl = *(uint32_t *)la;
                if ((bl & 0x0F000000) == 0x0B000000) {
                    uint32_t tgt = la + 8 + (uint32_t)(((int32_t)(bl << 8)) >> 6);
                    dump_words(tgt, 16, w, sizeof(w));
                    CRASHLOG("STUB", "cpu=ARM9 bl_at=%08lx target=%08lx words=%s", (unsigned long)la, (unsigned long)tgt, w);
                    dump_words(tgt + 64, 16, w, sizeof(w));
                    CRASHLOG("STUB2", "cpu=ARM9 at=%08lx words=%s", (unsigned long)(tgt + 64), w);
                }
            }
        }
        CRASHLOG("MEMMAP", "cpu=ARM9 dsi_mode=%d pc_region=%d sp_region=%d lr_region=%d",
                 isDSiMode(), mpuRegionGet(fault_pc), mpuRegionGet(r[13]),
                 mpuRegionGet(r[14]));
        if (crash_hang_extra) crash_hang_extra();      // GBA state (frame, pc, timing, DMA, stack guard)
        tm_capture_screen_state("arm9_exception");
        printf("CRASH.LOG written.\n");
    } else {
        printf("SD busy: no CRASH.LOG.\n");
    }
    crash_auto_reboot();
}

static void write_arm7_crash(void)
{
    odsi_mbox_t *m = ODSI_MBOX;
    volatile uint32_t *r = m->arm7_regs;
    CRASHLOG("EXCEPTION", "cpu=ARM7 kind=ARM7_EXCEPTION pc=%08lx stage=%s",
             (unsigned long)r[15], (const char *)crash_stage);
    CRASHLOG("REGS", "cpu=ARM7 r0=%08lx r1=%08lx r2=%08lx r3=%08lx r4=%08lx r5=%08lx "
             "r6=%08lx r7=%08lx r8=%08lx r9=%08lx r10=%08lx r11=%08lx r12=%08lx "
             "sp=%08lx lr=%08lx r15=%08lx cpsr=%08lx spsr=not_captured",
             (unsigned long)r[0], (unsigned long)r[1], (unsigned long)r[2],
             (unsigned long)r[3], (unsigned long)r[4], (unsigned long)r[5],
             (unsigned long)r[6], (unsigned long)r[7], (unsigned long)r[8],
             (unsigned long)r[9], (unsigned long)r[10], (unsigned long)r[11],
             (unsigned long)r[12], (unsigned long)r[13], (unsigned long)r[14],
             (unsigned long)r[15], (unsigned long)r[16]);
}

// ------------------------------------------------------------ watchdog --
// Rule: BlocksDS forbids file I/O (errno = thread-local) inside an IRQ.
// The watchdog IRQ only reads state. For a main-loop hang it redirects the
// IRQ return into hang_entry_*, which runs hang_report() in normal context.

extern void hang_entry_thumb(void);
extern void hang_entry_arm(void);

static volatile uint32_t hang_pc, hang_spsr;
static volatile bool arm7_crash_flag, arm7_hang_flag;
static volatile bool pending_hang;      // hang seen while the SD was busy

__attribute__((noinline)) static ARM_CODE uint32_t read_spsr_irq(void)
{
    uint32_t v, old;
    asm volatile(
        "mrs %1, cpsr\n"
        "msr cpsr_c, #0x92\n"      // IRQ mode, IRQ off
        "mrs %0, spsr\n"
        "msr cpsr_c, %1\n"
        : "=r"(v), "=&r"(old));
    return v;
}

// ARM7 watchdog line (odsi_shared.h): ARM9 is its only writer.
static void wd7_publish(uint32_t armed)
{
    odsi_wd7_t *w = ODSI_WD7;
    w->armed = armed;
    w->arm9_beat = crash_main_beat;
    DC_FlushRange(w, sizeof(*w));
}

static volatile bool wd7_frozen;        // test: the published beat stops (ARM9 keeps running)

// ARM7 stopped: no SD, no Wi-Fi, no restart. Show the ARM7 stage markers
// (odsi_shared.h, ODSI_A7DIAG) and the ARM9 state on the bottom screen,
// every watchdog tick (live values). IRQ context: direct map writes only.
void bot_put(int row, const char *s);   // main.c
static void hex_at(char *p, uint32_t v, int n)
{
    for (int i = n - 1; i >= 0; i--) { p[i] = "0123456789ABCDEF"[v & 15]; v >>= 4; }
}
static void a7_show(void)
{
    odsi_a7diag_t *d = ODSI_A7DIAG;
    DC_InvalidateRange((void *)d, 32);
    odsi_mbox_t *m = ODSI_MBOX;
    char l[33];
    //            0         1         2         3
    //            01234567890123456789012345678901
    memcpy(l,    "ARM7 STOP hb=........ v=........", 33); hex_at(l + 13, m->arm7_heartbeat, 8); hex_at(l + 24, d->vbl_n, 8); bot_put(18, l);
    memcpy(l,    "V=. F=... M=. IE=........ c=..  ", 33);
    hex_at(l + 2, d->vbl, 1); hex_at(l + 6, d->fifo, 3); hex_at(l + 12, d->main, 1); hex_at(l + 17, d->ime_ie, 8);
    hex_at(l + 28, m->arm7_crash_valid == 0xC7A5C7A5u, 2); bot_put(19, l);
    memcpy(l,    "SD in=........ out=........     ", 33); hex_at(l + 6, d->sd_in, 8); hex_at(l + 19, d->sd_out, 8); bot_put(20, l);
    memcpy(l,    "SD last=........ fs9=. beat=....", 33);
    hex_at(l + 8, d->sd_last, 8); hex_at(l + 21, tm_fs_busy ? 1 : 0, 1); hex_at(l + 28, crash_main_beat, 4); bot_put(21, l);
    if (m->arm7_crash_valid == 0xC7A5C7A5u) {           // ARM7 exception: pc, lr, cpsr
        memcpy(l, "A7 pc=........ lr=........ ..   ", 33);
        hex_at(l + 6, m->arm7_regs[15], 8); hex_at(l + 18, m->arm7_regs[14], 8); hex_at(l + 27, m->arm7_regs[16], 2); bot_put(22, l);
    }
    const char *st = (const char *)crash_stage;
    memcpy(l, "stage:                          ", 33);
    for (int i = 0; i < 25 && st && st[i]; i++) l[7 + i] = st[i];
    bot_put(23, l);
}
void crash_a7_show_test(void) { a7_show(); }   // autorun A7SHOW (main.c): draw, read back, log

// Stack guard (set by the GBA run): 4 painted words at the low end of the DTCM
// stack (gba_core is below). The watchdog tick checks them; a change sets
// crash_stack_bad (the run reports stack_overflow). No cost in the GBA paths.
volatile const uint32_t *crash_stack_guard;
volatile bool crash_stack_bad;
static void watchdog_tick(void)
{
    if (crash_stack_guard && !crash_stack_bad) {
        volatile const uint32_t *gw = crash_stack_guard;
        if (gw[0] != 0x57AC57ACu || gw[1] != 0x57AC57ACu || gw[2] != 0x57AC57ACu || gw[3] != 0x57AC57ACu)
            crash_stack_bad = true;
    }
    if (!wd_enabled)
        return;
    if (!wd7_frozen)
        { wd7_publish(ODSI_WD7_MAGIC); box_tick(); }   // the beat value stops changing when the main loop stops

    static uint32_t wd_pause_ticks;
    if (crash_wd_pause && crash_main_beat == wd_last_beat && ++wd_pause_ticks < 30 * WD_HZ) {
        wd_same_count = 0;      // a known blocking call: allowed for up to 30 s
    } else if (crash_main_beat == wd_last_beat) {
        wd_same_count = card_works() ? 0 : wd_same_count + 1;
        // Escalation: the hang could not be reported (SD busy or another
        // CPU mode) and it lasts 12 s more. Reboot now, without file I/O.
        if (wd_reported_hang && wd_same_count >= WD_HANG_TICKS + 12 * WD_HZ) {
            wd_enabled = false;
            REG_IME = 1;          // systemReboot needs the FIFO IRQ to reach ARM7
            systemReboot();
        }
        if (wd_same_count >= WD_HANG_TICKS && !wd_reported_hang) {
            wd_reported_hang = true;
            main_waits();                         // T299: does not come back when it can write the black box
            uint32_t spsr = read_spsr_irq();
            uint32_t mode = spsr & 0x1F;
            // BIOS IRQ frame at the IRQ stack top: {r0-r3, r12, lr}.
            volatile uint32_t *ret = (volatile uint32_t *)((uintptr_t)__sp_irq - 4);
            hang_pc = *ret - 4;
            hang_spsr = spsr;
            if (!tm_fs_busy && (mode == 0x1F || mode == 0x10)) {
                uint32_t target = (spsr & 0x20) ? ((uint32_t)hang_entry_thumb & ~1u)
                                                 : (uint32_t)hang_entry_arm;
                *ret = target + 4;   // BIOS returns with "subs pc, lr, #4"
            } else {
                pending_hang = true;
            }
        }
    } else {
        wd_last_beat = crash_main_beat;
        wd_same_count = 0;
        wd_pause_ticks = 0;
        wd_reported_hang = false;
    }

    odsi_mbox_t *m = ODSI_MBOX;
    DC_InvalidateRange(m, 128);
    if (m->arm7_crash_valid == 0xC7A5C7A5u && !wd_reported_arm7) {
        wd_reported_arm7 = true;
        arm7_crash_flag = true;
    }
    if (m->arm7_heartbeat == wd_last_arm7) {
        if (++wd_arm7_same == WD_HANG_TICKS) {
            arm7_hang_flag = true;
            BG_PALETTE_SUB[0] = RGB15(31, 0, 0);    // bottom screen red: ARM7 stopped (no SD, no restart)
        }
        if (wd_arm7_same >= WD_HANG_TICKS) a7_show();   // the markers, live
    } else {
        wd_last_arm7 = m->arm7_heartbeat;
        wd_arm7_same = 0;
    }
}

// Normal context. saved[0..12] = R0-R12, saved[13] = LR of the hung code.
void (*crash_hang_extra)(void);
void hang_report(uint32_t *saved, uint32_t sp)
{
    wd_enabled = false;
    uint32_t r[16];
    for (int i = 0; i < 13; i++)
        r[i] = saved[i];
    r[13] = sp;
    r[14] = saved[13];
    r[15] = hang_pc;
    bool thumb = (hang_spsr & 0x20) != 0;

    char stack[200];
    dump_stack(sp, stack, sizeof(stack));
    if (tm_sd_ok) {
        log_context();
        CRASHLOG("HANG", "cpu=ARM9 pc=%08lx thumb=%d mode=%s stage=%s beat=%lu timeout_ms=%d",
                 (unsigned long)hang_pc, thumb, mode_name(hang_spsr),
                 (const char *)crash_stage, (unsigned long)crash_main_beat,
                 WD_HANG_TICKS * 1000 / WD_HZ);
        CRASHLOG("REGS", "cpu=ARM9 r0=%08lx r1=%08lx r2=%08lx r3=%08lx r4=%08lx r5=%08lx "
                 "r6=%08lx r7=%08lx r8=%08lx r9=%08lx r10=%08lx r11=%08lx r12=%08lx "
                 "sp=%08lx lr=%08lx r15=%08lx cpsr=%08lx spsr=n/a",
                 (unsigned long)r[0], (unsigned long)r[1], (unsigned long)r[2],
                 (unsigned long)r[3], (unsigned long)r[4], (unsigned long)r[5],
                 (unsigned long)r[6], (unsigned long)r[7], (unsigned long)r[8],
                 (unsigned long)r[9], (unsigned long)r[10], (unsigned long)r[11],
                 (unsigned long)r[12], (unsigned long)r[13], (unsigned long)r[14],
                 (unsigned long)r[15], (unsigned long)hang_spsr);
        CRASHLOG("STACK", "cpu=ARM9 sp=%08lx words=%s", (unsigned long)sp, stack);
        CRASHLOG("MEMMAP", "cpu=ARM9 dsi_mode=%d pc_region=%d sp_region=%d",
                 isDSiMode(), mpuRegionGet(hang_pc), mpuRegionGet(sp));
        if (crash_hang_extra) crash_hang_extra();
        tm_capture_screen_state("arm9_hang");
    }
    consoleDemoInit(); setBrightness(3, 0);
    BG_PALETTE_SUB[0] = RGB15(8, 4, 0);
    printf("\x1b[2J*** OpenDSi HANG (ARM9) ***\n");
    printf("The main loop stopped for %d s.\n", WD_HANG_TICKS / WD_HZ);
    printf("PC  %08lx  %s %s\n", (unsigned long)hang_pc, mode_name(hang_spsr),
           thumb ? "THUMB" : "ARM");
    for (int i = 0; i < 16; i += 2)
        printf("R%-2d %08lx  R%-2d %08lx\n", i, (unsigned long)r[i], i + 1,
               (unsigned long)r[i + 1]);
    printf("stage: %s\n%s\n", (const char *)crash_stage,
           tm_sd_ok ? "CRASH.LOG written." : "No SD card: no log.");
    crash_auto_reboot();
}

void crash_init(void)
{
    setExceptionHandler(arm9_exception_handler); main_thr_set();
    odsi_mbox_t *m = ODSI_MBOX;
    memset(m, 0, sizeof(*m));
    m->magic = ODSI_MBOX_MAGIC;
    DC_FlushRange(m, sizeof(*m));
    box_clear();
    timerStart(WD_TIMER, ClockDivider_1024, TIMER_FREQ_1024(WD_HZ), watchdog_tick);
    wd_enabled = true;
}

void crash_stop(void)
{
    wd_enabled = false;
    timerStop(WD_TIMER);
    wd7_publish(0);                     // disarm the ARM7 watchdog (boot handoff)
}

void crash_poll(void)
{
    crash_main_beat++;
    if (tm_fs_busy || !tm_sd_ok)
        return;
    if (arm7_crash_flag) {
        arm7_crash_flag = false;
        write_arm7_crash();
    }
    if (arm7_hang_flag) {
        arm7_hang_flag = false;
        odsi_mbox_t *m = ODSI_MBOX;
        CRASHLOG("HANG", "cpu=ARM7 heartbeat=%lu stage=%s",
                 (unsigned long)m->arm7_heartbeat, (const char *)crash_stage);
    }
    if (pending_hang) {
        pending_hang = false;
        CRASHLOG("HANG", "cpu=ARM9 pc=%08lx spsr=%08lx stage=%s note=recovered_or_fs_busy",
                 (unsigned long)hang_pc, (unsigned long)hang_spsr, (const char *)crash_stage);
    }
}

void crash_test_arm9(int kind)
{
    if (kind == 0) {
        __builtin_trap();                       // undefined instruction
    } else {
        // 0x10000000 has no MPU region (0x00000000 is the ITCM mirror).
        volatile uint32_t *bad = (volatile uint32_t *)0x10000000;
        *bad = 0xDEADBEEF;                      // data abort
    }
}

__attribute__((noinline, section(".late9"))) static void test_wait(void) { for (int i = 0; i < 60; i++) { crash_main_beat++; swiWaitForVBlank(); } }   // the watchdog is armed by its first tick
__attribute__((noinline, section(".late9"))) void crash_test_hang_fs(void)
{
    test_wait();
    crash_stage = "hang_test_fs_busy";
    tm_fs_busy = true;      // looks like a hang inside an SD access
    while (1)
        ;
}

__attribute__((noinline, section(".late9"))) void crash_test_hang(void)
{
    crash_stage = "hang_test";
    while (1)
        ;
}

// ARM9 stops with IRQs off: no ARM9 watchdog, no FIFO. The ARM7 watchdog
// must restart the console after ODSI_WD7_S seconds.
__attribute__((noinline, section(".late9"))) void crash_test_hard_hang(void)
{
    test_wait(); box_pad_ref();
    crash_stage = "hang_test_hard";
    REG_IME = 0;
    setCPSR(getCPSR() | 0x80u);
    while (1)
        ;
}

// The ARM7 watchdog fires when the published ARM9 beat stops: freeze it,
// keep the ARM9 alive, report when ARM7 sets wd7_fired (it restarts right
// after; melonDS does not restart, so the report is the test result).
void crash_test_wd7_probe(void)
{
    crash_stage = "wd7_probe";
    odsi_mbox_t *m = ODSI_MBOX;
    m->wd7_fired = 0;
    DC_FlushRange(m, sizeof(*m));
    wd7_frozen = true;
    uint32_t t0 = tm_ms();
    while (tm_ms() - t0 < (ODSI_WD7_S + 30) * 1000u) {
        crash_poll();
        swiWaitForVBlank();
        DC_InvalidateRange(m, sizeof(*m));
        if (m->wd7_fired) {
            TRAPLOG("WD7_FIRED", "after_ms=%lu frames=%lu", (unsigned long)(tm_ms() - t0), (unsigned long)m->wd7_fired);
            tm_flush();
            break;
        }
    }
    if (!m->wd7_fired) TRAPLOG("WD7_FIRED", "never after_ms=%lu", (unsigned long)(tm_ms() - t0));
    wd7_frozen = false;
}
