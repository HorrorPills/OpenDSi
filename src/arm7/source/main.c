// OpenDSi ARM7 core. Clean-room code.
// Jobs: input, RTC, Wi-Fi (DSWiFi), heartbeat, crash record, boot handoff.
#include <nds.h>
#include <dswifi7.h>
#include <stddef.h>
#include <string.h>

#include <nds/arm7/sdmmc.h>
#include <nds/arm7/codec.h>
#include "../../cardeng/card.h"
#include "../../common/odsi_shared.h"

// Boot stub in boot7.s. Position independent. Runs from VRAM.
extern const uint8_t boot7_stub_start[];
extern const uint8_t boot7_stub_end[];

// The asm stub reads these offsets. Keep them in sync with boot7.s.
_Static_assert(offsetof(odsi_mbox_t, boot_state) == 84, "boot_state");
_Static_assert(offsetof(odsi_mbox_t, arm7_src) == 88, "arm7_src");
_Static_assert(offsetof(odsi_mbox_t, arm7_entry) == 100, "arm7_entry");
_Static_assert(offsetof(odsi_mbox_t, arm7i_len) == 112, "arm7i_len");

#define ARM7_STUB_ADDR 0x06000000u   // VRAM C, mapped to ARM7 by ARM9

static volatile bool exit_loop = false;
static volatile bool boot_request = false;
static volatile bool crash_request = false;
static volatile bool wd7_reboot = false;
static volatile bool hw_get, hw_set, rtc_set;     // DSi volume / backlight (I2C in the main loop)

static void power_button_cb(void)
{
    exit_loop = true;
}

// libnds storage (SD) FIFO handlers (installSystemFIFO: FIFO_STORAGE value32
// and datamsg), wrapped: entry / exit counts in the ARM7 marker line (an
// ARM7 stop inside an SD command shows there).
extern void storageMsgHandler(int bytes, void *userdata);
extern void storageValueHandler(u32 value, void *userdata);
// The SD card and the Wi-Fi chip take turns. A Wi-Fi transfer inside an SD transfer stopped the ARM7 (DSi 2026-11-25, 2026-12-05, and
// 2026-12-25 twice in the upload mode: a game sent by Wi-Fi while the next block was read). DSWiFi asks before each step.
bool wifi_twl_hold(void) { return ODSI_A7DIAG->sd_in != ODSI_A7DIAG->sd_out; }
extern void wifi_twl_resume(void);
static void sd_msg_wrap(int bytes, void *userdata)
{
    odsi_a7diag_t *d = ODSI_A7DIAG;
    d->sd_last = 0x80000000u | (u32)bytes;
    d->sd_in++;
    storageMsgHandler(bytes, userdata);
    d->sd_out++;
    if (isDSiMode()) wifi_twl_resume();
}
static void sd_value_wrap(u32 value, void *userdata)
{
    odsi_a7diag_t *d = ODSI_A7DIAG;
    d->sd_last = value & 0x7FFFFFFFu;
    d->sd_in++;
    storageValueHandler(value, userdata);
    d->sd_out++;
    if (isDSiMode()) wifi_twl_resume();
}

static uint32_t a7_note[43];                       // T305: an exception of the ARM7: 1, r0-r15, cpsr, spsr, 24 return addresses
// T209: the black box goes to its own sector (odsi_shared.h), from the main loop, just before the restart.
static void box_write(void)
{
    volatile uint32_t *b = ODSI_BOX; uint32_t *t = (uint32_t *)(ODSI_MBOX_ADDR + ODSI_BOX_OFFSET + 512), s = b[1];
    if (!isDSiMode() || b[0] != ODSI_BOX_MAGIC || !s || b[2] != ~s) return;
    if (SDMMC_readSectors(SDMMC_DEV_CARD, s, t, 1) || t[0] != ODSI_BOX_MAGIC || t[1] != s || t[2] != ~s) return;   // not our sector: no write
    for (int i = 0; i < 128; i++) t[i] = b[i];
    if (a7_note[0]) { t[14] = 4; t[15] = ODSI_A7DIAG->vbl_n / 60; for (int i = 0; i < 18; i++) t[16 + i] = a7_note[1 + i]; for (int i = 0; i < 24; i++) t[52 + i] = a7_note[19 + i]; }
    for (int k = 0; k < 2; k++) {                                // the texts: stage, game
        const char *p = (const char *)b[11 + k]; char *o = (char *)(t + (k ? 84 : 80)); int n = k ? 47 : 15;
        if ((uint32_t)p < 0x02000000u || (uint32_t)p >= 0x02F80000u) p = "?";
        while (n-- && *p) *o++ = *p++;
        *o = 0;
    }
    const volatile uint32_t *d = (const volatile uint32_t *)ODSI_A7DIAG;
    for (int i = 0; i < 8; i++) t[96 + i] = d[i];
    t[3] = 1;
    SDMMC_writeSectors(SDMMC_DEV_CARD, s, t, 1);
}

static void vblank_handler(void)
{
    odsi_a7diag_t *d = ODSI_A7DIAG;
    d->vbl = 1;
    d->vbl_n++;
    d->ime_ie = (REG_IME ? 0x80000000u : 0) | (REG_IE & 0x7FFFFFFFu);
    inputGetAndSend();
    d->vbl = 2;
    // DSWiFi needs this each frame: it moves data between ARM7 and ARM9.
    // Without it a scan reports 0 networks (found by bisect, 2026-11-25).
    // Not while this IRQ interrupts an SD command (libnds runs the storage
    // FIFO handler with IME on): DSi stop 2026-12-05, Mother 3 gba_scan:
    // SD in = out + 1, V = 2 (Wifi_Update never returned). Next frame then.
    if (d->sd_in == d->sd_out)
        Wifi_Update();
    d->vbl = 3;
    odsi_mbox_t *m = ODSI_MBOX;
    m->arm7_heartbeat++;
    // Watchdog of the ARM9 (odsi_shared.h): restart when its beat stops.
    static uint32_t wd_last, wd_frames;
    odsi_wd7_t *w = ODSI_WD7;
    if (w->armed == ODSI_WD7_MAGIC && w->pad[0] == ODSI_WD7_DEAD && wd_frames < ODSI_WD7_S * 60) wd_frames = ODSI_WD7_S * 60;   // T209: no wait
    else if (w->armed != ODSI_WD7_MAGIC || w->arm9_beat != wd_last) {
        wd_last = w->arm9_beat;
        wd_frames = 0;
    } else if (++wd_frames == ODSI_WD7_S * 60) {
        m->wd7_fired = wd_frames;       // ARM9 (if alive) can still log it: restart 2 s later
    } else if (wd_frames >= ODSI_WD7_S * 60 + 360) {
        systemReboot();                 // the main loop did not act in 4 s: restart from the IRQ
    } else if (wd_frames >= ODSI_WD7_S * 60 + 120) {
        wd7_reboot = true;              // main loop: I2C work outside the IRQ
    }
    d->vbl = 0;
}

static bool sound_on;
// Master volume (mailbox snd_master; 0 = full): applied after enableSound.
static void master_volume(void)
{
    u32 v = ODSI_MBOX->snd_master;
    REG_SOUNDCNT = (u16)((REG_SOUNDCNT & ~0x7Fu) | (v ? (v & 0x7F) : 0x7F));
}

static void odsi_fifo_cmd(u32 value);
static void odsi_fifo_handler(u32 value, void *userdata)
{
    (void)userdata;
    ODSI_A7DIAG->fifo = 0x100u | (value & 0xFF);
    odsi_fifo_cmd(value);
    ODSI_A7DIAG->fifo = value & 0xFF;
}

static void odsi_fifo_cmd(u32 value)
{
    switch (value) {
    case ODSI_CMD_PING:
        fifoSendValue32(ODSI_FIFO, ODSI_MBOX->arm7_heartbeat);
        break;
    case ODSI_CMD_BOOT:
        boot_request = true;
        break;
    case ODSI_CMD_CRASHTEST:
        if (crash_request) __builtin_trap();         // sent twice: here, inside the interrupt
        crash_request = true;
        break;
    case ODSI_CMD_SND_START: {                     // two looped 8-bit PCM channels
        odsi_mbox_t *m = ODSI_MBOX;
        if (!sound_on) { enableSound(); sound_on = true; }
        master_volume();
        for (int ch = 0; ch < 2; ch++) {
            SCHANNEL_CR(ch) = 0;
            SCHANNEL_SOURCE(ch) = m->snd_src[ch];
            SCHANNEL_TIMER(ch) = (u16)m->snd_timer;
            SCHANNEL_REPEAT_POINT(ch) = 0;
            SCHANNEL_LENGTH(ch) = m->snd_words;
        }
        for (int ch = 0; ch < 2; ch++)
            SCHANNEL_CR(ch) = SCHANNEL_ENABLE | SOUND_REPEAT | SOUND_FORMAT_8BIT |
                              SOUND_VOL(m->snd_vol[ch]) | SOUND_PAN(m->snd_pan[ch]);
        break;
    }
    case ODSI_CMD_JINGLE: {                        // UI jingle: one 8-bit PCM sample, once
        odsi_mbox_t *m = ODSI_MBOX;
        if (!sound_on) { enableSound(); sound_on = true; }
        master_volume();
        SCHANNEL_CR(0) = 0;
        SCHANNEL_SOURCE(0) = m->snd_src[0];
        SCHANNEL_TIMER(0) = (u16)m->snd_timer;
        SCHANNEL_REPEAT_POINT(0) = 0;
        SCHANNEL_LENGTH(0) = m->snd_words;
        SCHANNEL_CR(0) = SCHANNEL_ENABLE | SOUND_ONE_SHOT | SOUND_FORMAT_8BIT |
                         SOUND_VOL(m->snd_vol[0]) | SOUND_PAN(m->snd_pan[0]);
        break;
    }
    case ODSI_CMD_HW_GET: hw_get = true; break;
    case ODSI_CMD_HW_SET: hw_set = true; break;
    case ODSI_CMD_RTC_SET: rtc_set = true; break;
    case ODSI_CMD_SND_RATE:                        // playback speed follows the game speed
        SCHANNEL_TIMER(0) = (u16)ODSI_MBOX->snd_timer;
        SCHANNEL_TIMER(1) = (u16)ODSI_MBOX->snd_timer;
        break;
    case ODSI_CMD_SND_SET: {                       // T199: per stream
        odsi_mbox_t *m = ODSI_MBOX;
        if (!sound_on) { enableSound(); sound_on = true; }
        master_volume();
        // T373: a GBA gives each side the full level of a stream. A DS channel with pan 64 gives half of it to each side, so every stream has
        // two channels with the same samples: channel ch for the left side (or the only side), channel ch + 4 for the right side.
        u32 cr[6]; cr[0] = cr[1] = 0;
        for (int ch = 0; ch < 2; ch++) {
            if (!m->ds[ch].act) continue;
            u32 both = m->ds[ch].pan == 64;
            cr[ch] = SCHANNEL_ENABLE | SOUND_REPEAT | SOUND_FORMAT_8BIT | SOUND_VOL(m->ds[ch].vol) | SOUND_PAN(both ? 0 : m->ds[ch].pan);
            cr[ch + 4] = SCHANNEL_ENABLE | SOUND_REPEAT | SOUND_FORMAT_8BIT | SOUND_VOL(both ? m->ds[ch].vol : 0) | SOUND_PAN(127);
            for (int c = ch; c < 6; c += 4) {
                if (m->ds[ch].act == 1) {
                    SCHANNEL_CR(c) = 0;
                    SCHANNEL_SOURCE(c) = m->snd_src[ch];
                    SCHANNEL_REPEAT_POINT(c) = 0;
                    SCHANNEL_LENGTH(c) = m->snd_words;
                }
                SCHANNEL_TIMER(c) = m->ds[ch].timer;
            }
        }
        for (int ch = 0; ch < 2; ch++) if (cr[ch]) { SCHANNEL_CR(ch) = cr[ch]; SCHANNEL_CR(ch + 4) = cr[ch + 4]; }   // still on: no restart, only volume and side
        break;
    }
    case ODSI_CMD_SND_STOP:
        SCHANNEL_CR(0) = 0;
        SCHANNEL_CR(1) = 0;
        SCHANNEL_CR(4) = 0;                        // T373
        SCHANNEL_CR(5) = 0;
        break;
    case ODSI_CMD_PSG: {                           // GBA PSG channels (arm9 psg.c)
        odsi_mbox_t *m = ODSI_MBOX;
        if (!sound_on) { enableSound(); sound_on = true; master_volume(); }
        static const u8 chan[4] = { 8, 9, 2, 3 };  // 8, 9: the DS square-wave channels
        for (int c = 0; c < 4; c++) {
            int ch = chan[c];
            if (!m->psg[c].on) { SCHANNEL_CR(ch) = 0; continue; }
            u32 cr = SCHANNEL_ENABLE | SOUND_VOL(m->psg[c].vol) | (1u << 8) | SOUND_PAN(m->psg[c].pan);      // T322: a divider, T373: 2 (was 4)
            if (c < 2) cr |= (3u << 29) | ((u32)m->psg[c].duty << 24);          // PSG square, duty
            else cr |= SOUND_REPEAT | SOUND_FORMAT_8BIT;
            if (m->psg[c].restart || !(SCHANNEL_CR(ch) & SCHANNEL_ENABLE)) {
                SCHANNEL_CR(ch) = 0;
                if (c >= 2) {
                    SCHANNEL_SOURCE(ch) = c == 2 ? m->psg_wave_src : m->psg_noise_src[m->psg[c].duty & 1];
                    SCHANNEL_REPEAT_POINT(ch) = 0;
                    SCHANNEL_LENGTH(ch) = c == 2 ? (m->psg[c].duty ? 64 / 4 : 32 / 4) : m->psg[c].duty ? 508 / 4 : 32764 / 4;
                }
            }
            SCHANNEL_TIMER(ch) = m->psg[c].timer;
            SCHANNEL_CR(ch) = cr;
        }
        break;
    }
    default:
        break;
    }
}

// T305: after an exception of the ARM7 nothing on the card worked any more: no log, no restart. So it goes on here, in WRAM-A, with clean stacks, the VBlank and the
// SD interrupt only (nothing of Wi-Fi, sound, touch): write the black box, restart. The restart comes in any case, 4 s later from the VBlank interrupt.
#define TWL7 __attribute__((noinline, long_call, section(".twl.text")))
static uint32_t a7_stack[96];                      // the library's own place for the exception stack is on top of the interrupt vector
TWL7 static void a7_rescue_vbl(void) { static uint32_t n; ODSI_A7DIAG->vbl_n++; if (++n == 240) systemReboot(); }
TWL7 static void a7_rescue(void)
{
    irqSet(IRQ_VBLANK, a7_rescue_vbl);
    REG_IE = IRQ_VBLANK; REG_AUXIE = IRQ_SDMMC; REG_IF = ~0u; REG_IME = 1;
    setCPSR(getCPSR() & ~0x80u);
    box_write();
    systemReboot();
    while (1) { }
}
__attribute__((naked, target("arm"), noinline, long_call, section(".twl.text"))) static void a7_clean(void (*fn)(void))
{
    asm volatile("msr cpsr_c, #0xD2\n ldr sp, =__sp_irq\n msr cpsr_c, #0xD3\n ldr sp, =__sp_svc\n msr cpsr_c, #0xDF\n ldr sp, =__sp_usr\n bx r0\n .ltorg\n");
}
TWL7 static bool a7_is_ret(uint32_t w)              // an address of this program with a call in front of it
{
    if (!((w >= 0x037F8004 && w < 0x03801000) || (w >= 0x03000004 && w < 0x03007000))) return false;
    if (w & 1) { const uint16_t *q = (const uint16_t *)(w - 1); return ((q[-2] & 0xF800) == 0xF000 && (q[-1] & 0xC000) == 0xC000) || (q[-1] & 0xFF80) == 0x4700; }     // bl; bx (the library's way to call by address: "bl veneer")
    if (w & 2) return false;
    uint32_t x = ((const uint32_t *)w)[-1];
    return (x & 0x0F000000) == 0x0B000000 || (x & 0x0FFFFFF0) == 0x012FFF10;
}
TWL7 static void a7_rescue_start(const uint32_t *r, uint32_t spsr)
{
    REG_IME = 0;
    if (!a7_note[0]) {                              // (a second exception, in the rescue itself: only the restart)
        a7_note[0] = 1;
        for (int i = 0; i < 17; i++) a7_note[1 + i] = r[i];
        a7_note[18] = spsr;
        uint32_t sp = r[13] & ~3u; int k = 0;
        if (sp >= 0x037F8000 && sp < 0x0380FFC0) for (const uint32_t *p = (const uint32_t *)sp; (uint32_t)p < 0x0380FFC0 && k < 24; p++) if (a7_is_ret(*p)) a7_note[19 + k++] = *p;
        a7_clean(a7_rescue);
    }
    systemReboot();
    while (1) { }
}
// The ARM7 exception handler. It records registers in the mailbox.
// The ARM9 watchdog reads the record and writes CRASH.LOG.
static void arm7_exception_handler(void)
{
    odsi_mbox_t *m = ODSI_MBOX;
    for (int i = 0; i < 16; i++)
        m->arm7_regs[i] = (uint32_t)exceptionRegisters[i];
    m->arm7_regs[16] = getCPSR();
    m->arm7_spsr = *(volatile uint32_t *)0x0380FFD0;     // the BIOS puts spsr, r12 and the address there
    m->arm7_crash_valid = 0xC7A5C7A5u;
    if (isDSiMode()) a7_rescue_start((const uint32_t *)m->arm7_regs, m->arm7_spsr);
    while (1)
        ;
}

// The touch and sound chip to its DS mode: DS games know only the DS touch protocol (order and values: GBATEK, "nds_mode_tsc_init_list").
// Nothing of ours may talk to the chip after this.
static uint8_t rtc_rd(uint8_t c) { uint8_t cmd[1] = { c }, v[1] = { 0 }; rtcTransaction(cmd, 1, v, 1); return v[0]; }
// The clock chip has its own battery and keeps an interrupt signal that some program switched on, for ever. DS games listen to that line: with the
// "once a second" signal the ARM7 of Mario Kart DS did not sleep for half of each second, and the game got slower and faster in that beat (DSi, 2026-12-24).
// INT1 off; INT2 (an alarm) only if it has gone off. The time is not touched.
static uint32_t rtc_quiet(void)
{
    uint8_t s1 = rtc_rd(READ_STATUS_REG1), s2 = rtc_rd(READ_STATUS_REG2), keep = s2 & (s1 & STATUS_INT2 ? 0x30 : 0x70);
    if (keep != s2) { uint8_t w[2] = { WRITE_STATUS_REG2, keep }; rtcTransaction(w, 2, NULL, 0); }
    return (uint32_t)s2 | (uint32_t)s1 << 8 | (uint32_t)rtc_rd(READ_STATUS_REG2) << 16;
}
static void ds_chip_mode(void)
{
    static const uint8_t list[][3] = {
        {1, 0x26, 0xA7}, {1, 0x27, 0xA7},                              // speaker volume, left and right
        {1, 0x2E, 0x03}, {3, 0x03, 0x00}, {1, 0x21, 0x20}, {1, 0x22, 0xF0}, {1, 0x22, 0x70}, {0, 0x52, 0x80}, {0, 0x51, 0x00},
    };
    for (unsigned i = 0; i < sizeof list / sizeof list[0]; i++) cdcWriteReg(list[i][0], list[i][1], list[i][2]);
    cdcWriteReg(3, 0x02, cdcReadReg(3, 0x02) | 0x80);
    cdcWriteReg(0xFF, 0x05, 0x00);                                     // the last write: DS mode from here
    // The amplifier bit of the power registers belongs to the DS mode (DSi mode: no effect), and games expect it on (GBATEK: "And, set powerman[0].bit0=1").
    uint32_t pm = readPowerManagement(0);
    writePowerManagement(0, (pm & 0x3F) | 0x0D);                       // amplifier and both backlights
    uint32_t rq = rtc_quiet();                                         // for the record: status 2 before | status 1, status 2 after
    SH->p1[1] = 0x100 | pm | rq << 16; SH->p1[2] = 0x100 | readPowerManagement(0) | (rq >> 16) << 16;
    *(volatile uint16_t *)0x04004C04 |= 0x100;                          // wireless: the DS hardware (a DS game that starts it would wait for ever)
}
static void do_boot_handoff(void)
{
    // A DS card game: its SD engine must know how the card counts (sectors or bytes).
    if (isDSiMode() && ODSI_MBOX->apply_mbk == 2) { SdmmcInfo si; SDMMC_getDevInfo(SDMMC_DEV_CARD, &si); SH->sdhc = si.type >= 4; }
    // Stop the RTC timer and all IRQ sources before we leave libnds.
    REG_IME = 0;
    REG_IE = 0;
    REG_IF = ~0u;
    if (isDSiMode() && ODSI_MBOX->apply_mbk == 2) ds_chip_mode();       // interrupts are off: no touch read of ours can come between

    size_t len = (size_t)(boot7_stub_end - boot7_stub_start);
    volatile uint32_t *dst = (volatile uint32_t *)ARM7_STUB_ADDR;
    const uint32_t *src = (const uint32_t *)boot7_stub_start;
    for (size_t i = 0; i < (len + 3) / 4; i++)
        dst[i] = src[i];

    void (*stub)(uint32_t) = (void (*)(uint32_t))ARM7_STUB_ADDR;
    stub((uint32_t)ODSI_MBOX);
    while (1)
        ;
}

int main(void)
{
    // v150f: WRAM-A slots 1-3 open for the ARM9 (MBK9 bits 1-3 = write protect of their MBK1 settings;
    // MBK9 is R/W for the ARM7 only, GBATEK DSi New Shared WRAM). The ARM7 uses slot 0 only (.twl and
    // .twl_bss end at 0x03009108); the ARM9 translation tier takes slots 1-3 (xlate.c tier_map_a;
    // melonDS before this: mbk9=0000000f, wram_a=locked).
    if (isDSiMode()) REG_MBK9 &= ~0xEu;
    readUserSettings();
    ledBlink(0);
    touchInit();
    irqInit();
    fifoInit();

    extern volatile u32 *wifi_twl_diag;                 // our DSWiFi (third_party/dswifi_ipv4/arm7_safe.patch): its counters go to the ARM9
    if (isDSiMode()) wifi_twl_diag = ODSI_BOX + ODSI_WIFI_DIAG;
    installWifiFIFO();
    installSystemFIFO();

    setExceptionHandler(arm7_exception_handler); exceptionStack = (u32)(a7_stack + 96);

    // Sound power on here, once, before the VBlank IRQ (touch reads over SPI)
    // is on: enableSound() talks to the power chip over SPI. In the FIFO
    // handler (IRQ context, first SND_START / PSG) it could meet the VBlank
    // IRQ's touch read on the same bus: the ARM7 stopped at a game's audio
    // start (red bottom screen; Galactic Quest 2026-11-30, the "ev3" hang).
    enableSound();
    sound_on = true;

    fifoSetValue32Handler(ODSI_FIFO, odsi_fifo_handler, NULL);
    fifoSetDatamsgHandler(FIFO_STORAGE, sd_msg_wrap, NULL);      // after installSystemFIFO: replaces its SD handlers
    fifoSetValue32Handler(FIFO_STORAGE, sd_value_wrap, NULL);

    initClockIRQTimer(LIBNDS_DEFAULT_TIMER_RTC);

    irqSet(IRQ_VBLANK, vblank_handler);
    irqEnable(IRQ_VBLANK);

    setPowerButtonCB(power_button_cb);

    while (!exit_loop) {
        if (boot_request)
            do_boot_handoff();
        if (wd7_reboot) {
            wd7_reboot = false; box_write();
            systemReboot();             // (the VBlank IRQ restarts too, 4 s later, when the card does not answer)
        }
        if (rtc_set) {                     // internet clock (ARM9 clock.c): local time to the RTC
            odsi_mbox_t *m = ODSI_MBOX;
            rtc_set = false;
            rtcTimeAndDate t = { m->rtc.year, m->rtc.month, m->rtc.day, m->rtc.wday, m->rtc.hour, m->rtc.min, m->rtc.sec };
            int o = enterCriticalSection();     // the clock IRQ reads the RTC too
            int r = rtcTimeAndDateSet(&t);
            resyncClock();
            leaveCriticalSection(o);
            m->rtc.done = r == 0 ? 1 : 2;
        }
        if (hw_get && !isDSiMode()) {      // DS: only the battery-low bit (SPI, IRQs off: touch uses SPI too)
            odsi_mbox_t *m = ODSI_MBOX;
            hw_get = false;
            int o = enterCriticalSection();
            int low = readPowerManagement(PM_BATTERY_REG) & 1;
            leaveCriticalSection(o);
            m->hw.batt = (uint8_t)(0x40 | (low ? 1 : 15));
            m->hw.valid = 1;
        }
        if ((hw_set || hw_get) && isDSiMode()) {
            odsi_mbox_t *m = ODSI_MBOX;
            if (hw_set) {
                hw_set = false;
                i2cWriteRegister(I2C_PM, I2CREGPM_VOL, m->hw.vol > 31 ? 31 : m->hw.vol);
                i2cWriteRegister(I2C_PM, I2CREGPM_BACKLIGHT, m->hw.bright > 4 ? 4 : m->hw.bright);
            }
            hw_get = false;
            m->hw.vol = i2cReadRegister(I2C_PM, I2CREGPM_VOL);
            m->hw.bright = i2cReadRegister(I2C_PM, I2CREGPM_BACKLIGHT);
            m->hw.batt = (uint8_t)(0x40 | (i2cReadRegister(I2C_PM, I2CREGPM_BATTERY) & 0x8F));
            m->hw.valid = 1;
        }
        if (crash_request) {
            crash_request = false;
            // Execute an undefined ARM instruction to test the handler.
            __builtin_trap();
        }
        ODSI_A7DIAG->main = 1;
        swiWaitForVBlank();
        ODSI_A7DIAG->main = 2;
    }
    return 0;
}
