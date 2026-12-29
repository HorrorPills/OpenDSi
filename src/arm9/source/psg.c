// OpenDSi: GBA PSG channels 1-4 -> DS sound channel settings (see psg.h).
//
// Timers (GBATEK): length 256 Hz, sweep 128 Hz, envelope 64 Hz, run here
// from a 512 Hz sequencer, one GBA frame (280896 cycles) per call: settings
// change at most once per frame (games' music engines also update the
// channels once per frame).
//
// Level: each PSG channel at full volume spans a quarter of a Direct Sound
// channel at 100 % (GBATEK SOUNDBIAS). Direct Sound plays at DS volume 127,
// centred; a PSG channel at full volume, both sides: 32, centred. T322: in quarters (0..127, the DS divides by 4).
#include "psg.h"

#define SEQ_CYC 32768u                      // 16.78 MHz / 512

static uint16_t reg(const uint8_t *io, unsigned o) { return (uint16_t)(io[o] | io[o + 1] << 8); }

// Registers per channel: envelope/duty, frequency/control.
static const uint8_t ENV_REG[4] = { 0x62, 0x68, 0x72, 0x78 };
static const uint8_t CTL_REG[4] = { 0x64, 0x6C, 0x74, 0x7C };

void psg_reset(psg_t *s, const uint8_t trig[4])
{
    for (int c = 0; c < 4; c++) {
        s->seen[c] = trig[c];
        s->on[c] = false;
        s->vol[c] = s->env_t[c] = 0;
        s->len[c] = 0;
    }
    s->freq1 = 0;
    s->sweep_t = 0;
    s->cyc = 0;
    s->step = 0;
}

// Channel DAC: envelope channels with initial volume 0 and "decrease" are off.
static bool dac_on(const uint8_t *io, int c)
{
    if (c == 2) return io[0x70] & 0x80;
    return (reg(io, ENV_REG[c]) & 0xF800) != 0;
}

static int sweep_next(const psg_t *s, const uint8_t *io)
{
    int d = s->freq1 >> (io[0x60] & 7);
    return io[0x60] & 8 ? s->freq1 - d : s->freq1 + d;
}

static void trigger(psg_t *s, const uint8_t *io, int c)
{
    uint16_t e = reg(io, ENV_REG[c]);
    s->on[c] = true;
    s->len[c] = c == 2 ? (uint16_t)(256 - (e & 0xFF)) : (uint16_t)(64 - (e & 0x3F));
    s->vol[c] = (uint8_t)(e >> 12);
    s->env_t[c] = 0;
    if (c == 0) {
        s->freq1 = reg(io, CTL_REG[0]) & 0x7FF;
        s->sweep_t = 0;
        if ((io[0x60] & 7) && sweep_next(s, io) > 2047) s->on[0] = false;     // T381 (GBATEK: checked at the start too)
    }
}

static void step_length(psg_t *s, const uint8_t *io)
{
    for (int c = 0; c < 4; c++)
        if (s->on[c] && (reg(io, CTL_REG[c]) & 0x4000) && s->len[c] && !--s->len[c])
            s->on[c] = false;
}

static void step_sweep(psg_t *s, const uint8_t *io)
{
    unsigned r = io[0x60], t = (r >> 4) & 7, n = r & 7;
    if (!s->on[0] || !t || ++s->sweep_t < t) return;
    s->sweep_t = 0;
    int f = sweep_next(s, io);
    if (n && f >= 0 && f <= 2047) { s->freq1 = (uint16_t)f; f = sweep_next(s, io); }      // T381: and once more after the step
    if (f > 2047) s->on[0] = false;
}

static void step_envelope(psg_t *s, const uint8_t *io)
{
    for (int c = 0; c < 4; c++) {
        if (c == 2 || !s->on[c]) continue;
        uint16_t e = reg(io, ENV_REG[c]);
        unsigned n = (e >> 8) & 7;
        if (!n || ++s->env_t[c] < n) continue;
        s->env_t[c] = 0;
        if (e & 0x0800) { if (s->vol[c] < 15) s->vol[c]++; }
        else if (s->vol[c]) s->vol[c]--;
    }
}

void psg_frame(psg_t *s, const uint8_t *io, const uint8_t trig[4], psg_out_t out[4])
{
    bool master = io[0x84] & 0x80;
    for (int c = 0; c < 4; c++) {
        out[c].restart = 0;
        if (trig[c] != s->seen[c]) {
            s->seen[c] = trig[c];
            trigger(s, io, c);
            out[c].restart = 1;
        }
    }
    for (s->cyc += 280896; s->cyc >= SEQ_CYC; s->cyc -= SEQ_CYC) {
        s->step = (s->step + 1) & 7;
        if (!(s->step & 1)) step_length(s, io);
        if (s->step == 2 || s->step == 6) step_sweep(s, io);
        if (s->step == 7) step_envelope(s, io);
    }

    uint16_t l = reg(io, 0x80), h = reg(io, 0x82);
    unsigned ratio = (h & 3) == 0 ? 1 : (h & 3) == 1 ? 2 : 4;    // quarters
    unsigned vr = (l & 7) + 1, vl = ((l >> 4) & 7) + 1;        // eighths
    static const uint8_t duty_ds[4] = { 0, 1, 3, 5 };          // 12.5, 25, 50, 75 %
    for (int c = 0; c < 4; c++) {
        psg_out_t *o = &out[c];
        if (!master) s->on[c] = false;
        // Channel level in 1/60 of full.
        unsigned level;
        if (c == 2) {
            unsigned v = reg(io, 0x72);
            static const uint8_t wl[4] = { 0, 60, 30, 15 };
            level = (v & 0x8000) ? 45 : wl[(v >> 13) & 3];
        } else
            level = s->vol[c] * 4u;
        unsigned left = (l & (0x1000u << c)) ? vl : 0, right = (l & (0x0100u << c)) ? vr : 0;
        // vol = 4 * 16 * level * ratio * (left + right) / 8, rounded.
        unsigned num = 16u * level * ratio * (left + right), den = 60u * 8u, vol = (num + den / 2) / den;
        o->vol = (uint8_t)(vol > 127 ? 127 : vol);
        o->pan = left + right ? (uint8_t)((127u * right + (left + right) / 2) / (left + right)) : 64;
        o->on = master && s->on[c] && dac_on(io, c) && o->vol;
        uint16_t ctl = reg(io, CTL_REG[c]);
        uint32_t period;
        if (c < 2) {
            unsigned f = c == 0 && (io[0x60] & 0x70) ? s->freq1 : ctl & 0x7FF;
            period = (uint32_t)(((uint64_t)(2048 - f) * 16756991u) >> 20);     // 8 steps per wave
            o->duty = duty_ds[(reg(io, ENV_REG[c]) >> 6) & 3];
        } else if (c == 2) {
            period = (uint32_t)(((uint64_t)(2048 - (ctl & 0x7FF)) * 16756991u) >> 21);
            o->duty = (io[0x70] >> 5) & 1;
        } else {
            unsigned r = ctl & 7, sh = (ctl >> 4) & 15, r2 = r ? 2 * r : 1;
            period = (uint32_t)(((uint64_t)r2 * 16756991u << sh) >> 19);
            o->duty = (ctl >> 3) & 1;
            if (sh >= 14) o->on = 0;
        }
        o->period = period < 1 ? 1 : period > 0xFFFF ? 0xFFFF : (uint16_t)period;
    }
}

void psg_noise(int8_t *out, int len, bool seven)
{
    unsigned x = seven ? 0x40 : 0x4000, taps = seven ? 0x60 : 0x6000;
    for (int i = 0; i < len; i++) {
        unsigned carry = x & 1;
        x >>= 1;
        if (carry) x ^= taps;
        out[i] = carry ? 127 : -128;
        if (seven && i % 127 == 126) x = 0x40;
    }
}

void psg_wave(int8_t out[32], const uint8_t *w)
{
    for (int i = 0; i < 32; i++) {
        int digit = (i & 1) ? w[i / 2] & 15 : w[i / 2] >> 4;      // high nibble first
        out[i] = (int8_t)((digit - 8) * 16);
    }
}
