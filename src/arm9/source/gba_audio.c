// OpenDSi: GBA Direct Sound -> DS sound channels. Clean-room code.
//
// The core calls gbaa_run() for the bytes the GBA plays from FIFO A / B. They go into two looped ring buffers in main RAM that the
// ARM7 plays on DS channels 0 / 1. T199: each stream has its own rate (the GBA can use two timers), volume and side; changes
// take effect when the player reaches the sample they were made at. The write position is kept ~110 ms ahead of the player.
// A game below full speed makes too few samples: single periods of the sound are then repeated (cross-faded at a place where the
// wave fits), so the pitch stays right and there are no gaps. A game at full speed: every sample exactly once.
#include <nds.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../gbacore/gba.h"
#include "../../common/odsi_shared.h"
#include "gba_audio.h"

// Master volume in percent (main.c: /OpenDSi/volume.cfg, autorun VOLUME n).
u32 gbaa_volume_pct = 100;
#include "psg.h"
#include "telemetry.h"
#if defined(ARM9) && !defined(ODSI_DEV)
int odsi_memcmp(const void *a, const void *b, size_t n);   // T109 (nwcode.c)
#define memcmp odsi_memcmp
#endif

#define RING 8192                       // samples per channel (power of 2)
static s8 *ring GBA_DTCMB;               // v150g: DTCM                        // [2][RING]
void *gbaa_bufs(int i);                 // v148q: ring / psg_buf address (GBA_HEAP log)
static gba_t *ag;
static u32 wpos[2] GBA_DTCMB;            // v150h: DTCM                     // samples written (absolute)
static u32 last_t;
static bool ref_time(u32 *stamp, u8 *ch); static bool ref_due(u32 stamp, u32 ch);   // T199: PSG in step with the streams
#define COLD9 __attribute__((noinline, long_call, section(".late9x")))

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

// T199: the PSG channels are heard at once, the FIFO streams ~110 ms later: music that uses both was out of step. The settings of
// each frame wait until the player of the FIFO stream reaches that frame.
#define PQ 16
static struct { psg_out_t o[4]; s8 w[32]; u32 stamp; u8 ch, timed; } pq[PQ] __attribute__((section(".late9x.d")));
static u8 pq_h, pq_t;
static void psg_apply(psg_out_t out[4], const s8 *w)
{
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

COLD9 static void rec_frame(void);
COLD9 static void psg_update(void)
{
    rec_frame();
    if (!psg_buf) return;
    u32 h = pq_h & (PQ - 1);
    psg_frame(&psg, ag->io, ag->psg_trig, pq[h].o);
    psg_wave(pq[h].w, &ag->io[0x90]);
    pq[h].timed = ref_time(&pq[h].stamp, &pq[h].ch);
    pq_h++;
    psg_out_t out[4]; const s8 *w = NULL; u8 rs = 0;
    while (pq_t != pq_h) {
        u32 t = pq_t & (PQ - 1);
        if (pq[t].timed && (u8)(pq_h - pq_t) < PQ && !ref_due(pq[t].stamp, pq[t].ch)) break;
        for (int c = 0; c < 4; c++) { out[c] = pq[t].o[c]; if (out[c].restart) rs |= (u8)(1u << c); }
        w = pq[t].w; pq_t++;
    }
    if (!w) return;
    for (int c = 0; c < 4; c++) if (rs >> c & 1) out[c].restart = 1;          // two frames at once: no lost note start
    psg_apply(out, w);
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
    memset(psg_sent, 0, sizeof(psg_sent)); pq_h = pq_t = 0;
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
// ---- recorder of a player's run (GBA): one line of 32 bytes per GBA frame, the last 8192 frames (137 s at full speed). Only if the file
// /OpenDSi/test/gbaplay.bin is on the card (it is never made here), only DSi. RAM: above the heap limit, free during a GBA run. It only
// reads: the game's result stays exact. Decoder: src/tools/nds/gbaplay.py.
#define REC_FILE "sd:/OpenDSi/test/gbaplay.bin"
#define REC ((u32 *)0x02F90000)
#define REC_N 8192u
static u32 rec_on __attribute__((section(".late9x.d"))), rec_i __attribute__((section(".late9x.d")));
static u16 rec_smp[2] __attribute__((section(".late9x.d")));
void gba_rec_run(u32 *q);                                 // gba_run.c: words 0, 1, 6
COLD9 static void rec_begin(void)
{
    rec_on = rec_i = 0;
    if (!isDSiMode()) return;
    FILE *f = fopen(REC_FILE, "rb");
    if (!f) return;
    fseek(f, 0, SEEK_END); rec_on = ftell(f) >= (long)(512 + REC_N * 32); fclose(f);
}
COLD9 static void rec_end(void)
{
    if (!rec_on) return;
    static u32 h[128] __attribute__((section(".late9x.d"))); FILE *f = fopen(REC_FILE, "rb+"); bool ok = false;
    h[0] = 0x43455247; h[1] = rec_i; h[2] = REC_N; memcpy(h + 4, ag ? ag->rom_pages[0] ? (const void *)(ag->rom_pages[0] + 0xA0) : "?" : "?", ag && ag->rom_pages[0] ? 16 : 1);
    if (f) { ok = fwrite(h, 1, 512, f) == 512 && fwrite(REC, 1, REC_N * 32, f) == REC_N * 32; if (fclose(f)) ok = false; }
    TRAPLOG("GBA_RECORD", "frames=%lu ok=%d", (unsigned long)rec_i, ok);
    rec_on = 0;
}
static u32 timer_period(const gba_t *g, int t)
{
    static const u8 shift[4] = { 0, 6, 8, 10 };
    u16 ctl = *(const u16 *)&g->io[0x102 + 4 * t];
    return (0x10000u - g->tm_reload[t]) << shift[ctl & 3];
}

typedef struct { u32 pos, per; u8 vol, pan; } sev_t;    // settings from sample pos on
typedef struct {
    u8 on, idle, fast, qh, qt;
    s8 last;                            // last sample: the GBA holds it while the stream stands
    u8 vol, pan;                        // now on the DS channel
    u32 nom, now;                       // DS timer period at the GBA rate, period in use (16.76 MHz ticks)
    u32 w0, z;                          // write position at the last frame; cleared up to here
    s32 lat, lead;                      // wanted / present samples ahead of the player
    u32 rate;
    u64 played;                         // samples played, 16.16
    sev_t key, q[8];                    // last queued settings; queue
} sst_t;
static sst_t ss[2] __attribute__((section(".late9x.d")));
static u32 snd_resyncs, snd_splices, snd_events, snd_starts, snd_frames, snd_idle;
#define WINIT 2400                      // write position of a stream that does not play yet
#define HEAD 1200                       // least room between the writer and the player's back

// Hot path (~2 calls per frame): the bytes only go into the ring. The rest is done once per frame.
GBA_NWS(gbaa_sample) void gbaa_sample(void *ctx, int ch, s8 v)
{
    (void)ctx;
    ring[ch * RING + (wpos[ch]++ & (RING - 1))] = v;
}

// T174: n bytes of a FIFO (32-byte ring, from position q on), then z zeros. By words when both sides have the same alignment.
typedef u32 __attribute__((may_alias)) u32r;
GBA_NWT3 __attribute__((noinline, optimize("O2"))) void gbaa_run(u32 ch, const u8 *fifo, u32 q, u32 n, u32 z)
{
    s8 *d = ring + ch * RING; u32 w = wpos[ch];
    wpos[ch] = w + n + z;
    if (!((q ^ w) & 3)) {
        for (; n && (w & 3); n--) d[w++ & (RING - 1)] = (s8)fifo[q++ & 31];
        for (; n >= 4; n -= 4, w += 4, q += 4) *(u32r *)(d + (w & (RING - 1))) = *(const u32r *)(fifo + (q & 31));
    }
    for (; n; n--) d[w++ & (RING - 1)] = (s8)fifo[q++ & 31];
    for (; z; z--) d[w++ & (RING - 1)] = 0;
}

COLD9 static void snd_reset(void)
{
    memset(ss, 0, sizeof(ss));
    wpos[0] = wpos[1] = ss[0].w0 = ss[1].w0 = WINIT;
    snd_resyncs = snd_splices = snd_events = snd_starts = snd_frames = snd_idle = 0;
}

void gbaa_begin(gba_t *g)
{
    if (!ring) ring = aligned_alloc(32, 2 * RING);
    snd_reset();
    if (ring) { memset(ring, 0, 2 * RING); DC_FlushRange(ring, 2 * RING); }
    ag = g;
    last_t = cpuGetTiming();
    g->on_sample = ring ? gbaa_sample : NULL;
    psg_begin();
    rec_begin();
}

COLD9 static void flush_span(const s8 *r, u32 a, u32 b)      // positions a..b - 1
{
    if ((s32)(b - a) <= 0) return;
    if (b - a >= RING) { DC_FlushRange(r, RING); return; }
    u32 x = a & (RING - 1), y = b & (RING - 1);
    if (x < y) DC_FlushRange(r + x, y - x);
    else { DC_FlushRange(r + x, RING - x); if (y) DC_FlushRange(r, y); }
}

COLD9 static void fill(s8 *r, u32 a, u32 b, s8 v) { for (; (s32)(b - a) > 0; a++) r[a & (RING - 1)] = v; }

// The lag (lo..hi samples) at which the last 96 samples before w are most like the ones before them.
COLD9 __attribute__((optimize("O2"), target("arm"))) static u32 best_lag(const s8 *r, u32 w, u32 lo, u32 hi)
{
    s8 t[24]; u32 best = lo, bs = ~0u, w0 = w - 96;
    for (u32 i = 0; i < 24; i++) t[i] = r[(w0 + 4 * i) & (RING - 1)];
    for (u32 pass = 0; pass < 2; pass++) {
        u32 a = pass ? (best > lo + 2 ? best - 2 : lo) : lo, b = pass ? (best + 2 < hi ? best + 2 : hi) : hi, st = pass ? 1 : 3;
        for (u32 l = a; l <= b; l += st) {
            u32 s = 0, p = w0 - l;
            for (u32 i = 0; i < 24 && s < bs; i++) { s32 e = t[i] - r[(p + 4 * i) & (RING - 1)]; s += (u32)(e < 0 ? -e : e); }
            if (s < bs) { bs = s; best = l; }
        }
    }
    return best;
}

// The last l samples once more: from w on a copy; the 48 samples before the joint fade over to the ones l earlier.
COLD9 __attribute__((optimize("O2"), target("arm"))) static void repeat(s8 *r, u32 w, u32 l)
{
    for (u32 j = 0; j < l; j++) r[(w + j) & (RING - 1)] = r[(w - l + j) & (RING - 1)];
    for (s32 k = 47; k >= 0; k--) {                           // newest first: the source is never a changed sample
        s8 *x = &r[(w - 48 + (u32)k) & (RING - 1)];
        *x = (s8)((*x * (47 - k) + r[(w - 48 + (u32)k - l) & (RING - 1)] * (k + 1)) / 48);
    }
}

static u32 pos_now(const sst_t *s) { return (u32)(s->played >> 16); }

COLD9 static sev_t settings(int ch, u16 h)
{
    sev_t e; e.pos = 0;
    e.per = timer_period(ag, (h >> (10 + 4 * ch)) & 1);
    u32 en = (h >> (8 + 4 * ch)) & 3;                         // bit 0 right, bit 1 left
    e.vol = en ? ((h >> (2 + ch)) & 1 ? 127 : 64) : 0;
    e.pan = en == 1 ? 127 : en == 2 ? 0 : 64;
    return e;
}

COLD9 static void use(sst_t *s, const sev_t *e)
{
    if (e->per >= 256 && e->per < 0x2000) {                   // 65.5 kHz ... 2 kHz
        s->nom = (u32)((u64)e->per * 16756991u / 16777216u);
        s->rate = 16777216u / e->per;
        s32 l = (s32)(s->rate * 11 / 100);
        s->lat = l < 1000 ? 1000 : l > WINIT ? WINIT : l;
    }
    s->vol = e->vol; s->pan = e->pan;
}

// Once per GBA frame: start, settings, distance between writer and player.
COLD9 static void snd_frame(void)
{
    u32 t = cpuGetTiming(), dt = t - last_t; last_t = t;
    if (!ring || !ag) return;
    u16 h = *(const u16 *)&ag->io[0x82]; bool mon = ag->io[0x84] & 0x80;
    odsi_mbox_t *m = ODSI_MBOX; u8 act[2] = { 0, 0 }; u32 lags[4], nl = 0; s32 pre0 = -1; u32 now0 = 0;
    for (int ch = 0; ch < 2; ch++) {
        sst_t *s = &ss[ch]; s8 *r = ring + ch * RING; u32 n = wpos[ch] - s->w0; rec_smp[ch] = (u16)n;
        sev_t e = settings(ch, h);
        if (!s->on) {
            if (!n) continue;
            if (e.per < 256 || e.per >= 0x2000 || n > 2000) { wpos[ch] = s->w0 = WINIT; continue; }
            use(s, &e); s->key = e; s->now = s->nom;
            u32 at = (u32)s->lat;                             // the player starts at 0: silence up to lat, then these samples
            if (at != WINIT) { memmove(r + at, r + WINIT, n); memset(r + at + n, 0, WINIT - at); }
            s->played = 0; s->w0 = at; wpos[ch] = at + n; s->z = 0; s->on = 1; act[ch] = 1; snd_starts++;
            DC_FlushRange(r, RING);
            s->lead = (s32)wpos[ch]; s->w0 = wpos[ch]; s->last = r[(wpos[ch] - 1) & (RING - 1)];
            continue;
        }
        s->played += ((u64)dt << 16) / (2u * s->now);
        u32 p = pos_now(s), w = wpos[ch], dirty = s->w0; s32 lead = (s32)(w - p);
        s->idle = !n || e.per < 256 || e.per >= 0x2000;       // stopped, or a timer that is no sound rate (V-Rally 3: 1 Hz)
        if (s->idle) {                                        // the GBA plays nothing new: hold the last value (off: 0)
            snd_idle++; w = s->w0; lead = (s32)(w - p);
            if (lead < s->lat) {
                if (lead < 0) w = p;
                fill(r, w, p + (u32)s->lat, mon ? s->last : 0); w = p + (u32)s->lat;
            }
        } else {
            if (e.per != s->key.per || e.vol != s->key.vol || e.pan != s->key.pan) {
                e.pos = s->w0; s->key = e; snd_events++;
                if ((u8)(s->qh - s->qt) == 8) use(s, &s->q[s->qt++ & 7]);
                s->q[s->qh++ & 7] = e;
            }
            if (lead < 32 || lead > RING - HEAD) {            // dry (a long stop) or too far ahead (no speed limit)
                u32 to = p + (u32)s->lat, k = n > (u32)s->lat ? (u32)s->lat : n;
                if (lead < 32) {                              // the new samples after a silence
                    for (u32 i = 1; i <= k; i++) r[(to - i) & (RING - 1)] = r[(w - i) & (RING - 1)];
                    fill(r, p, to - k, 0); dirty = p;
                }
                w = to; snd_resyncs++;
            } else if (lead < s->lat / 2) {                   // slower than the GBA: repeat periods
                bool same = ch && pre0 == lead && now0 == s->now;   // A and B in step: the same places (stereo)
                if (!ch) { pre0 = lead; now0 = s->now; }
                dirty = s->w0 - 48;
                for (u32 k = 0; k < 4 && (s32)(w - p) < s->lat / 2; k++) {
                    u32 lag;
                    u32 hi = s->rate / 36, lo = s->rate / 90, room = (s32)(w - p) > 128 + (s32)lo ? w - p - 128 : lo;
                    if (hi > room) hi = room;
                    lag = same && k < nl ? lags[k] : best_lag(r, w, lo, hi);
                    if (!ch) lags[nl++] = lag;
                    repeat(r, w, lag); w += lag; snd_splices++;
                }
            }
        }
        if (!s->idle) s->last = r[(w - 1) & (RING - 1)];
        flush_span(r, dirty, w);
        wpos[ch] = s->w0 = w;
        s->lead = lead = (s32)(w - p);
        u32 z1 = p - 64;                                      // behind the player: silence (a stop of the console is no loop of sound)
        if ((s32)(z1 - s->z) > 0) { if (z1 - s->z > RING - HEAD) s->z = z1 - 1024; fill(r, s->z, z1, 0); flush_span(r, s->z, z1); s->z = z1; }
        // Settings the player has reached; 1 % faster while far ahead (the DS screen is 0.17 % faster than the GBA's).
        u32 v0 = s->vol, a0 = s->pan;
        while (s->qt != s->qh && (s32)(p - s->q[s->qt & 7].pos) >= 0) use(s, &s->q[s->qt++ & 7]);
        s->fast = s->fast ? lead > s->lat * 9 / 8 : lead > s->lat * 3 / 2;
        u32 now = s->fast ? s->nom * 99 / 100 : s->nom;
        if (now != s->now || v0 != s->vol || a0 != s->pan) { s->now = now; act[ch] = 2; }
    }
    snd_frames++;
    if (!(act[0] | act[1])) return;
    for (int ch = 0; ch < 2; ch++) {
        m->ds[ch].act = act[ch]; m->ds[ch].timer = (u16)(0x10000u - ss[ch].now);
        m->ds[ch].vol = ss[ch].vol; m->ds[ch].pan = ss[ch].pan;
        m->snd_src[ch] = (u32)(uintptr_t)(ring + ch * RING);
    }
    m->snd_words = RING / 4;
    m->snd_master = gbaa_volume_pct >= 100 ? 0 : (u8)(gbaa_volume_pct * 127 / 100 ? gbaa_volume_pct * 127 / 100 : 1);
    bool st = act[0] == 1 || act[1] == 1;
    if (st) DC_FlushRange(m, sizeof(*m)); else DC_FlushRange(m->ds, 32);
    fifoSendValue32(ODSI_FIFO, ODSI_CMD_SND_SET);
    if (st)
        TRAPLOG("GBA_AUDIO", "start a=%u b=%u rate=%lu/%lu vol=%u/%u pan=%u/%u", act[0], act[1], (unsigned long)ss[0].rate, (unsigned long)ss[1].rate,
                ss[0].vol, ss[1].vol, ss[0].pan, ss[1].pan);
}

COLD9 static void rec_frame(void)
{
    if (!rec_on) return;
    static u32 p[4] __attribute__((section(".late9x.d")));
    u32 *q = REC + (rec_i++ & (REC_N - 1)) * 8;
    gba_rec_run(q);
    q[2] = (u16)ss[0].lead | (u32)(u16)ss[1].lead << 16;
    q[3] = rec_smp[0] | (u32)rec_smp[1] << 16;
    q[4] = ((snd_splices - p[0]) & 255) | ((snd_resyncs - p[1]) & 255) << 8 | ((snd_events - p[2]) & 255) << 16
         | (u32)(ss[0].on | ss[0].idle << 1 | ss[0].fast << 2 | ss[1].on << 4 | ss[1].idle << 5 | ss[1].fast << 6) << 24;
    q[5] = *(const u16 *)&ag->io[0x82] | (u32)ag->io[0x84] << 16 | ((psg_cmds - p[3]) & 255) << 24;
    q[7] = (u16)ss[0].rate | ss[1].rate << 16;
    p[0] = snd_splices; p[1] = snd_resyncs; p[2] = snd_events; p[3] = psg_cmds;
}
COLD9 static bool ref_time(u32 *stamp, u8 *ch)
{
    int c = ss[0].on && !ss[0].idle ? 0 : ss[1].on && !ss[1].idle ? 1 : ss[0].on ? 0 : 1;
    if (!ss[c].on) return false;
    *stamp = wpos[c]; *ch = (u8)c;
    return true;
}
COLD9 static bool ref_due(u32 stamp, u32 ch) { return (s32)(pos_now(&ss[ch]) - stamp) >= 0; }

void gbaa_frame(void)
{
    snd_frame();
    if (ag) psg_update();
}

void gbaa_end(void)
{
    rec_end();
    psg_end();
    if (ss[0].on | ss[1].on) fifoSendValue32(ODSI_FIFO, ODSI_CMD_SND_STOP);
    if (ag) ag->on_sample = NULL;
    TRAPLOG("GBA_AUDIO", "end frames=%lu starts=%lu resyncs=%lu repeats=%lu changes=%lu idle=%lu", (unsigned long)snd_frames,
            (unsigned long)snd_starts, (unsigned long)snd_resyncs, (unsigned long)snd_splices, (unsigned long)snd_events, (unsigned long)snd_idle);
    ss[0].on = ss[1].on = 0;
}

// Sound buffer below its target: the frontend may skip the VBlank wait (only for VBlanks the game really missed).
bool gbaa_wants_more(void)
{
    for (int ch = 0; ch < 2; ch++) if (ss[ch].on && !ss[ch].idle) return ss[ch].lead < ss[ch].lat;
    return false;
}

void *gbaa_bufs(int i) { return i ? (void *)psg_buf : (void *)ring; }
