// OpenDSi: GBA Direct Sound -> DS sound channels. Clean-room code.
//
// The core calls gbaa_sample() for every byte the GBA plays from FIFO A/B
// (one per overflow of the sound timer). The bytes go into two looped ring
// buffers in main RAM that the ARM7 plays on DS channels 0/1 at the GBA
// sample rate. Play position = time since the start (bus clock), so the
// write position is kept LAT samples ahead of it. If the game runs slower
// than real time, it makes fewer samples than the DS plays: the playback
// rate then follows the buffer level (slightly lower pitch, no gaps). Only
// if the buffer still runs dry, the writer jumps ahead (short silence).
#include <nds.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include "../../gbacore/gba.h"
#include "../../common/odsi_shared.h"
#include "gba_audio.h"

// Master volume in percent (main.c: /OpenDSi/volume.cfg, autorun VOLUME n).
u32 gbaa_volume_pct = 100;
#include "psg.h"
#include "telemetry.h"

#define RING 8192                       // samples per channel (power of 2)
#define LAT 1800                        // write lead (about 135 ms at 13379 Hz): absorbs SD page loads

static s8 *ring;                        // [2][RING]
void *gbaa_bufs(int i);                 // v148q: ring / psg_buf address (GBA_HEAP log)
static gba_t *ag;
static bool started;
static u32 wpos[2];                     // samples written (absolute)
static u32 ds_period;                   // DS channel timer period now (16.76 MHz ticks)
static u32 ds_nominal;                  // period at the GBA sample rate
static u64 played_fp;                   // samples played, 16.16 fixed point
static u32 gba_period;                  // GBA timer period (16.78 MHz cycles)
static u64 ticks;                       // bus clock ticks since start
static u32 last_t;
static u32 resyncs, rate_changes, frames_n, frames_true;

// PSG channels 1-4 (psg.c), updated once per frame.
static psg_t psg;
static s8 *psg_buf;                     // wave (32), 7-bit noise (508), 15-bit noise (32764)
static psg_out_t psg_sent[4];
static u32 psg_notes, psg_cmds;
#define PSG_BUF_WAVE   0
#define PSG_BUF_NOISE7 32
#define PSG_BUF_NOISE  (32 + PSG_NOISE7_LEN + 4)            // word aligned
#define PSG_BUF_SIZE   (PSG_BUF_NOISE + PSG_NOISE15_LEN)

GBA_NWS(psg_send) static void psg_send(const psg_out_t out[4])
{
    odsi_mbox_t *m = ODSI_MBOX;
    for (int c = 0; c < 4; c++) {
        m->psg[c].on = out[c].on;
        m->psg[c].restart = out[c].restart;
        m->psg[c].duty = out[c].duty;
        m->psg[c].vol = out[c].vol;
        m->psg[c].pan = out[c].pan;
        m->psg[c].timer = (u16)(0x10000u - out[c].period);
    }
    DC_FlushRange(m->psg, sizeof(odsi_mbox_t) - offsetof(odsi_mbox_t, psg));
    fifoSendValue32(ODSI_FIFO, ODSI_CMD_PSG);
    psg_cmds++;
}

static void psg_update(void)
{
    if (!psg_buf) return;
    psg_out_t out[4];
    psg_frame(&psg, ag->io, ag->psg_trig, out);
    s8 w[32];
    psg_wave(w, &ag->io[0x90]);
    if (memcmp(w, psg_buf + PSG_BUF_WAVE, 32)) {
        memcpy(psg_buf + PSG_BUF_WAVE, w, 32);
        DC_FlushRange(psg_buf + PSG_BUF_WAVE, 32);
    }
    bool change = false;
    for (int c = 0; c < 4; c++) {
        if (c == 3 && out[c].duty != psg_sent[c].duty) out[c].restart = 1;   // other noise table
        if (out[c].on && out[c].restart) psg_notes++;
        if (out[c].on != psg_sent[c].on || (out[c].on && (out[c].restart || out[c].duty != psg_sent[c].duty
                || out[c].vol != psg_sent[c].vol || out[c].pan != psg_sent[c].pan || out[c].period != psg_sent[c].period)))
            change = true;
    }
    if (change) {
        psg_send(out);
        memcpy(psg_sent, out, sizeof(psg_sent));
    }
}

// v148t: called before the ROM cache takes the heap (gba_run.c), so these
// buffers never fail late (v148r bench: SHOTS AUTO left no room -> no PSG sound).
void gbaa_prealloc(void)
{
    if (!ring) ring = aligned_alloc(32, 2 * RING);
    if (!psg_buf) {
        psg_buf = aligned_alloc(32, (PSG_BUF_SIZE + 31) & ~31);
        if (!psg_buf) return;
        memset(psg_buf, 0, PSG_BUF_WAVE + 32);
        psg_noise(psg_buf + PSG_BUF_NOISE7, PSG_NOISE7_LEN, true);
        psg_noise(psg_buf + PSG_BUF_NOISE, PSG_NOISE15_LEN, false);
        DC_FlushRange(psg_buf, PSG_BUF_SIZE);
    }
}

static void psg_begin(void)
{
    if (!psg_buf) gbaa_prealloc();
    if (!psg_buf) return;
    odsi_mbox_t *m = ODSI_MBOX;
    m->psg_wave_src = (u32)(uintptr_t)(psg_buf + PSG_BUF_WAVE);
    m->psg_noise_src[0] = (u32)(uintptr_t)(psg_buf + PSG_BUF_NOISE);
    m->psg_noise_src[1] = (u32)(uintptr_t)(psg_buf + PSG_BUF_NOISE7);
    psg_reset(&psg, ag->psg_trig);
    memset(psg_sent, 0, sizeof(psg_sent));
    psg_notes = psg_cmds = 0;
}

static void psg_end(void)
{
    if (!psg_buf) return;
    psg_out_t off[4];
    memset(off, 0, sizeof(off));
    psg_send(off);
    TRAPLOG("GBA_PSG", "note_starts=%lu updates=%lu", (unsigned long)psg_notes, (unsigned long)psg_cmds);
}
static s32 last_lead = 1 << 30;          // samples ahead of the player (no sound: huge)
// One GBA frame in bus-clock ticks: 280896 cycles * 33513982 / 16777216.
#define GBA_FRAME_TICKS 561114u

static u32 timer_period(const gba_t *g, int t)
{
    static const u8 shift[4] = { 0, 6, 8, 10 };
    u16 ctl = *(const u16 *)&g->io[0x102 + 4 * t];
    return (0x10000u - g->tm_reload[t]) << shift[ctl & 3];
}

static u8 pan_of(u16 h, int r_bit, int l_bit)
{
    bool r = h & (1u << r_bit), l = h & (1u << l_bit);
    return r && l ? 64 : r ? 127 : 0;
}

static void start(void)
{
    u16 h = *(const u16 *)&ag->io[0x82];
    gba_period = timer_period(ag, (h >> 10) & 1);
    if (!gba_period) return;
    ds_period = (u32)((u64)gba_period * 16756991u / 16777216u);
    if (!ds_period || ds_period > 0xFFFF / 2) return;
    ds_nominal = ds_period;
    played_fp = 0;
    memset(ring, 0, 2 * RING);
    wpos[0] = wpos[1] = LAT;
    DC_FlushRange(ring, 2 * RING);
    odsi_mbox_t *m = ODSI_MBOX;
    m->snd_src[0] = (u32)(uintptr_t)ring;
    m->snd_src[1] = (u32)(uintptr_t)(ring + RING);
    m->snd_words = RING / 4;
    m->snd_timer = 0x10000u - ds_period;
    bool ra = h & 0x300, rb = h & 0x3000;
    m->snd_vol[0] = ra ? ((h & 4) ? 127 : 64) : 0;
    m->snd_vol[1] = rb ? ((h & 8) ? 127 : 64) : 0;
    m->snd_pan[0] = pan_of(h, 8, 9);
    m->snd_pan[1] = pan_of(h, 12, 13);
    m->snd_master = gbaa_volume_pct >= 100 ? 0 : (u8)(gbaa_volume_pct * 127 / 100 ? gbaa_volume_pct * 127 / 100 : 1);
    DC_FlushRange(m, sizeof(*m));
    ticks = 0;
    last_t = cpuGetTiming();
    fifoSendValue32(ODSI_FIFO, ODSI_CMD_SND_START);
    started = true;
    TRAPLOG("GBA_AUDIO", "start gba_period=%lu rate_hz=%lu vol=%u/%u pan=%u/%u",
            (unsigned long)gba_period, (unsigned long)(16777216u / gba_period),
            m->snd_vol[0], m->snd_vol[1], m->snd_pan[0], m->snd_pan[1]);
}

GBA_NWS(gbaa_sample) void gbaa_sample(void *ctx, int ch, s8 v)
{
    (void)ctx;
    if (!started) {
        start();
        if (!started) return;
    }
    ring[ch * RING + (wpos[ch]++ & (RING - 1))] = v;
}

void gbaa_begin(gba_t *g)
{
    ag = g;
    started = false;
    resyncs = rate_changes = frames_n = frames_true = 0;
    last_lead = 1 << 30;
    if (!ring) ring = aligned_alloc(32, 2 * RING);
    g->on_sample = ring ? gbaa_sample : NULL;
    psg_begin();
}

// Once per GBA frame: keep the writer ahead of the player, flush the ring.
void gbaa_frame(void)
{
    if (ag) psg_update();
    if (!started) return;
    u32 t = cpuGetTiming();
    u32 dt = t - last_t;
    ticks += dt;
    last_t = t;
    u16 h = *(const u16 *)&ag->io[0x82];
    if (timer_period(ag, (h >> 10) & 1) != gba_period) {     // new sample rate: restart
        fifoSendValue32(ODSI_FIFO, ODSI_CMD_SND_STOP);
        started = false;
        return;
    }
    (void)ticks;
    played_fp += ((u64)dt << 16) / (2u * ds_period);
    u32 played = (u32)(played_fp >> 16);
    // Pitch: the GBA rate, always (the emulator refills the buffer by running
    // early frames without the VBlank wait: gba_run.c play_frame). Only if
    // the buffer is nearly empty, play slower (emergency, instead of a gap);
    // far over the target (the DS screen runs 0.17 % fast), play 1 % faster.
    s32 lead = (s32)(wpos[0] - played);
    last_lead = lead;
    if (lead >= 64 && lead <= RING - 64) {
        u32 want = ds_nominal;
        if (lead < LAT / 2) want = (u32)((u64)ds_nominal * (LAT + (LAT / 2 - lead)) / LAT);
        else if (lead > LAT * 3 / 2) want = ds_nominal * 99 / 100;
        if (want > ds_nominal * 10 / 7) want = ds_nominal * 10 / 7;
        if (want != ds_period) {
            ds_period = want;
            ODSI_MBOX->snd_timer = 0x10000u - ds_period;
            DC_FlushRange(ODSI_MBOX, sizeof(odsi_mbox_t));
            fifoSendValue32(ODSI_FIFO, ODSI_CMD_SND_RATE);
            rate_changes++;
        }
    }
    frames_n++;
    if (ds_period <= ds_nominal * 101 / 100) frames_true++;     // pitch within 1 %
    for (int ch = 0; ch < 2; ch++) {
        lead = (s32)(wpos[ch] - played);
        if (lead < 32 || lead > RING - 64) {                     // dry or too far ahead: jump
            u32 to = played + LAT;
            for (u32 p = played + 16; p != to; p++) ring[ch * RING + (p & (RING - 1))] = 0;
            wpos[ch] = to;
            resyncs++;
        }
    }
    DC_FlushRange(ring, 2 * RING);
}

void gbaa_end(void)
{
    psg_end();
    if (started) fifoSendValue32(ODSI_FIFO, ODSI_CMD_SND_STOP);
    started = false;
    if (ag) ag->on_sample = NULL;
    TRAPLOG("GBA_AUDIO", "end resyncs=%lu rate_changes=%lu period=%lu nominal=%lu true_pitch_pct=%lu",
            (unsigned long)resyncs, (unsigned long)rate_changes, (unsigned long)ds_period,
            (unsigned long)ds_nominal, (unsigned long)(frames_n ? frames_true * 100 / frames_n : 0));
}

// Audio buffer below its target: the frontend may skip the VBlank wait.
bool gbaa_wants_more(void)
{
    return started && last_lead < LAT;
}

void *gbaa_bufs(int i) { return i ? (void *)psg_buf : (void *)ring; }
