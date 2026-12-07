// OpenDSi ARM7 core. Clean-room code.
// Jobs: input, RTC, Wi-Fi (DSWiFi), heartbeat, crash record, boot handoff.
#include <nds.h>
#include <dswifi7.h>
#include <stddef.h>
#include <string.h>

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

static void power_button_cb(void)
{
    exit_loop = true;
}

// libnds storage (SD) FIFO handlers (installSystemFIFO: FIFO_STORAGE value32
// and datamsg), wrapped: entry / exit counts in the ARM7 marker line (an
// ARM7 stop inside an SD command shows there).
extern void storageMsgHandler(int bytes, void *userdata);
extern void storageValueHandler(u32 value, void *userdata);
static void sd_msg_wrap(int bytes, void *userdata)
{
    odsi_a7diag_t *d = ODSI_A7DIAG;
    d->sd_last = 0x80000000u | (u32)bytes;
    d->sd_in++;
    storageMsgHandler(bytes, userdata);
    d->sd_out++;
}
static void sd_value_wrap(u32 value, void *userdata)
{
    odsi_a7diag_t *d = ODSI_A7DIAG;
    d->sd_last = value & 0x7FFFFFFFu;
    d->sd_in++;
    storageValueHandler(value, userdata);
    d->sd_out++;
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
    if (w->armed != ODSI_WD7_MAGIC || w->arm9_beat != wd_last) {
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
    case ODSI_CMD_SND_RATE:                        // playback speed follows the game speed
        SCHANNEL_TIMER(0) = (u16)ODSI_MBOX->snd_timer;
        SCHANNEL_TIMER(1) = (u16)ODSI_MBOX->snd_timer;
        break;
    case ODSI_CMD_SND_STOP:
        SCHANNEL_CR(0) = 0;
        SCHANNEL_CR(1) = 0;
        break;
    case ODSI_CMD_PSG: {                           // GBA PSG channels (arm9 psg.c)
        odsi_mbox_t *m = ODSI_MBOX;
        if (!sound_on) { enableSound(); sound_on = true; master_volume(); }
        static const u8 chan[4] = { 8, 9, 2, 3 };  // 8, 9: the DS square-wave channels
        for (int c = 0; c < 4; c++) {
            int ch = chan[c];
            if (!m->psg[c].on) { SCHANNEL_CR(ch) = 0; continue; }
            u32 cr = SCHANNEL_ENABLE | SOUND_VOL(m->psg[c].vol) | SOUND_PAN(m->psg[c].pan);
            if (c < 2) cr |= (3u << 29) | ((u32)m->psg[c].duty << 24);          // PSG square, duty
            else cr |= SOUND_REPEAT | SOUND_FORMAT_8BIT;
            if (m->psg[c].restart || !(SCHANNEL_CR(ch) & SCHANNEL_ENABLE)) {
                SCHANNEL_CR(ch) = 0;
                if (c >= 2) {
                    SCHANNEL_SOURCE(ch) = c == 2 ? m->psg_wave_src : m->psg_noise_src[m->psg[c].duty & 1];
                    SCHANNEL_REPEAT_POINT(ch) = 0;
                    SCHANNEL_LENGTH(ch) = c == 2 ? 32 / 4 : m->psg[c].duty ? 508 / 4 : 32764 / 4;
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

// The ARM7 exception handler. It records registers in the mailbox.
// The ARM9 watchdog reads the record and writes CRASH.LOG.
static void arm7_exception_handler(void)
{
    odsi_mbox_t *m = ODSI_MBOX;
    for (int i = 0; i < 16; i++)
        m->arm7_regs[i] = (uint32_t)exceptionRegisters[i];
    m->arm7_regs[16] = getCPSR();
    m->arm7_spsr = 0xFFFFFFFFu;   // not captured on ARM7 (see ARCHITECTURE.md)
    m->arm7_crash_valid = 0xC7A5C7A5u;
    while (1)
        ;
}

static void do_boot_handoff(void)
{
    // Stop the RTC timer and all IRQ sources before we leave libnds.
    REG_IME = 0;
    REG_IE = 0;
    REG_IF = ~0u;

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
    readUserSettings();
    ledBlink(0);
    touchInit();
    irqInit();
    fifoInit();

    installWifiFIFO();
    installSystemFIFO();

    setExceptionHandler(arm7_exception_handler);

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
        if (wd7_reboot)
            systemReboot();             // ARM7: I2C reset (DSi) / power control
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
