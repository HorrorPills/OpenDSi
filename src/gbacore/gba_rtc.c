// OpenDSi GBA core: cartridge real-time clock (Seiko S-3511A on the 4-bit
// cartridge port at 0x080000C4-C9). Clean-room code from the public GBATEK
// chapters "GBA Cart I/O Port (GPIO)", "GBA Cart Real-Time Clock (RTC)" and
// "DS Real-Time Clock (RTC)" (serial protocol; same chip family).
//
// The port registers are read through the ROM itself: while the game has the
// port readable, their values are written into the loaded copy of ROM page 0
// at those addresses (the bytes there are zero in the cartridge), so every
// read path (interpreter, translated code, DMA) sees them without a check.
// Only writes (gba_write16 to 0x080000C4-C9) reach this file.
//
// Time: seconds since 2000-01-01 00:00. Without a time source the clock
// starts at 2026-01-01 and follows emulated time: the Mac reference and the
// DSi test runs see the same values. Play mode sets g->rtc->now.
#include <string.h>
#include "gba.h"

#define RTC_BASE   820540800ull                 // 2026-01-01 00:00 in seconds since 2000
#define CYC_PER_S  16777216u

enum { S_IDLE, S_CMD, S_READ, S_WRITE, S_DONE };

#ifdef ARM9
#define RTC_COLD __attribute__((noinline, section(".latez")))      // T249: grown; the pad keeps the code behind at its place (cache sets)
#else
#define RTC_COLD
#endif
static u8 bcd(u32 v) { return (u8)((v / 10) << 4 | (v % 10)); }
static u32 unbcd(u8 v) { return (v >> 4) * 10u + (v & 15u); }
static bool leap(u32 y) { return y % 4 == 0 && (y % 100 || y % 400 == 0); }
static u32 month_days(u32 y, u32 m)
{
    static const u8 d[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    return d[(m - 1) % 12] + (m == 2 && leap(y));
}

static u64 source_seconds(gba_t *g)
{
    gba_rtc_t *c = g->rtc;
    if (c->now) return c->now(c->ctx);
    return RTC_BASE + (g->cycles + g->ins_pending) / CYC_PER_S;
}

// Clock value (s since 2000) -> the seven date/time bytes.
static void to_regs(const gba_rtc_t *c, u64 t, u8 *out)
{
    u32 days = (u32)(t / 86400), s = (u32)(t % 86400);
    u32 dow = (days + 6) % 7;                    // 2000-01-01 was a Saturday; 0 = Sunday
    u32 y = 2000;
    while (days >= 365u + leap(y)) { days -= 365u + leap(y); y++; }
    u32 m = 1;
    while (days >= month_days(y, m)) { days -= month_days(y, m); m++; }
    u32 hh = s / 3600, mm = s / 60 % 60, ss = s % 60;
    out[0] = bcd(y % 100);
    out[1] = bcd(m);
    out[2] = bcd(days + 1);
    out[3] = (u8)dow;
    out[4] = (c->status & 0x40) ? (u8)(bcd(hh) | (hh >= 12 ? 0x80 : 0))      // 24 h
                                : (u8)(bcd(hh % 12) | (hh >= 12 ? 0x80 : 0));
    out[5] = bcd(mm);
    out[6] = bcd(ss);
}

// Seven (or the last three) date/time bytes -> seconds since 2000.
static u64 from_regs(const gba_rtc_t *c, const u8 *in)
{
    u32 y = 2000 + unbcd(in[0]), m = unbcd(in[1] & 0x1F), d = unbcd(in[2] & 0x3F);
    if (m < 1 || m > 12) m = 1;
    if (d < 1) d = 1;
    u64 days = 0;
    for (u32 k = 2000; k < y; k++) days += 365u + leap(k);
    for (u32 k = 1; k < m; k++) days += month_days(y, k);
    days += d - 1;
    u32 hh = unbcd(in[4] & 0x3F);
    if (!(c->status & 0x40) && (in[4] & 0x80)) hh += 12;
    return days * 86400 + hh * 3600 + unbcd(in[5] & 0x7F) * 60 + unbcd(in[6] & 0x7F);
}

// Pins seen by the game: its outputs (direction 1) and the RTC's SIO.
static u8 pins(const gba_rtc_t *c)
{
    return (u8)(((c->data & c->dir) | ((c->chip_sio << 1) & ~c->dir)) & 0xF);
}

void gba_rtc_patch(gba_t *g, u8 *page0)
{
    gba_rtc_t *c = g->rtc;
    if (!c->live) return;
    if (c->ctrl & 1) {
        page0[0xC4] = pins(c); page0[0xC5] = 0;
        page0[0xC6] = c->dir;  page0[0xC7] = 0;
        page0[0xC8] = c->ctrl; page0[0xC9] = 0;
    } else if (c->have_orig) {
        memcpy(page0 + 0xC4, c->orig, 6);        // write-only: reads see the ROM
    }
}

static void patch_now(gba_t *g)
{
    u8 *p = gba_rom_page0_loaded(g);
    if (p) gba_rtc_patch(g, p);
}

static void force_reset(gba_t *g)
{
    gba_rtc_t *c = g->rtc;
    c->status = 0;
    c->offset = -(s64)source_seconds(g);         // 2000-01-01 00:00
}

static void command(gba_t *g, u8 b)
{
    gba_rtc_t *c = g->rtc;
    if ((b & 0x0F) != 0x06) {                    // sent MSB first: reverse
        u8 r = 0;
        for (int i = 0; i < 8; i++) r |= ((b >> i) & 1) << (7 - i);
        b = r;
        if ((b & 0x0F) != 0x06) { c->state = S_DONE; return; }
    }
    c->cmd = (b >> 4) & 7;
    bool rd = b & 0x80;
    c->idx = 0;
    memset(c->buf, 0xFF, sizeof(c->buf));
    u8 t[7];
    switch (c->cmd) {
    case 0: force_reset(g); c->len = 0; break;   // any access resets
    case 4: c->len = 1; c->buf[0] = c->status; if (rd) c->status &= 0x7F; break;
    case 2: c->len = 7; to_regs(c, source_seconds(g) + (u64)c->offset, c->buf); break;
    case 6: c->len = 3; to_regs(c, source_seconds(g) + (u64)c->offset, t); memcpy(c->buf, t + 4, 3); break;
    case 3: c->len = 0; break;                   // force IRQ: not connected
    default: c->len = 1; break;                  // always FF
    }
    c->state = rd ? S_READ : c->len ? S_WRITE : S_DONE;
}

static void write_done(gba_t *g)
{
    gba_rtc_t *c = g->rtc;
    if (c->cmd == 4)
        c->status = c->buf[0] & 0x6A;
    else if (c->cmd == 2 || c->cmd == 6) {
        u8 t[7];
        u64 now = source_seconds(g);
        to_regs(c, now + (u64)c->offset, t);
        if (c->cmd == 2) memcpy(t, c->buf, 7);
        else memcpy(t + 4, c->buf, 3);
        c->offset = (s64)from_regs(c, t) - (s64)now;
    }
    c->state = S_DONE;
}

// A port write changed the lines: run the serial protocol (LSB first; the
// chip samples SIO on a rising SCK edge and drives it on a falling one).
static void lines(gba_t *g)
{
    gba_rtc_t *c = g->rtc;
    u8 out = c->data & c->dir;
    bool sck = out & 1, sio = out & 2, cs = out & 4;
    if (!cs) {
        c->state = S_IDLE;
    } else if (!c->cs) {
        c->state = S_CMD; c->bit = 0; c->shift = 0;
    } else if (sck != c->sck) {
        if (sck && (c->state == S_CMD || c->state == S_WRITE)) {
            c->shift |= (u8)(sio << c->bit);
            if (++c->bit == 8) {
                u8 v = c->shift;
                c->bit = 0; c->shift = 0;
                if (c->state == S_CMD) command(g, v);
                else {
                    c->buf[c->idx++] = v;
                    if (c->idx >= c->len) write_done(g);
                }
            }
        } else if (!sck && c->state == S_READ) {
            c->chip_sio = c->idx < c->len ? (c->buf[c->idx] >> c->bit) & 1 : 1;
            if (++c->bit == 8) { c->bit = 0; c->idx++; }
        }
    }
    c->cs = cs;
    c->sck = sck;
}

RTC_COLD void gba_rtc_write(gba_t *g, u32 a, u16 v)
{
    gba_rtc_t *c = g->rtc;
    if ((a >> 24) - 8 >= 6) return;              // not Game Pak ROM space
    if (!c->live) {                              // T249: the clock's select and clock pins as outputs: a game with its own clock code
        a &= 0x01FFFFFF;                         // (rumble and tilt cartridges drive other pins)
        if (a == 0xC4) c->data = v & 0xF;
        else if (a == 0xC8) c->ctrl = v & 1;
        if (a != 0xC6 || (v & 5) != 5) return;
        c->live = true;
    }
    switch (a & 0x01FFFFFF) {
    case 0xC4: c->data = v & 0xF; lines(g); break;
    case 0xC6: c->dir = v & 0xF; lines(g); break;
    case 0xC8: c->ctrl = v & 1; break;
    default: return;
    }
    patch_now(g);
}

RTC_COLD void gba_rtc_reset(gba_t *g)
{
    gba_rtc_t *c = g->rtc;
    u64 (*now)(void *) = c->now;
    void *ctx = c->ctx;
    bool lib = c->lib;
    memset(c, 0, sizeof(*c));
    c->now = now; c->ctx = ctx; c->lib = c->live = lib;
    c->status = 0x40;                            // 24-hour mode, power never lost
    const u8 *p = gba_rom_page0(g);              // (no patch yet: have_orig is false)
    memcpy(c->orig, p + 0xC4, 6);
    c->have_orig = true;
}
#ifdef ARM9
__asm__(".pushsection .text.gba_rtc_patch, \"ax\", %progbits\n .space 0xd4\n .popsection\n");
#endif
