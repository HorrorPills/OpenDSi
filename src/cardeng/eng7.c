// OpenDSi card engine, ARM7 side: reads the ROM file from the SD card for the ARM9, and plays the save chip (SPI EEPROM / FRAM / flash). Clean-room code.
#include "card.h"
int step(void); void irq7(void); void crash7(void); static void leave(void); static uint32_t leaving; uint32_t old7;
#define R16(a) (*(volatile uint16_t *)(a))
#define R32(a) (*(volatile uint32_t *)(a))
#define SD 0x04004800u
// ---- SD card (controller already set up by the loader: clock, 4-bit bus, card in transfer state) ----
enum { ERRS = 0x807F0000, RESP_END = 1, DATA_END = 4, CARD_READY = 1 << 23, RX = 1 << 24, TX = 1 << 25, CMD_BUSY = 1 << 30 };
static uint32_t st(void) { return R16(SD + 0x1C) | (uint32_t)R16(SD + 0x1E) << 16; }
static void st_clr(uint32_t bits) { R16(SD + 0x1C) = (uint16_t)~bits; R16(SD + 0x1E) = (uint16_t)(~bits >> 16); }
static void start(uint32_t cmd, uint32_t sector, uint32_t n)
{
    for (uint32_t i = 0; i < 100000 && st() & CMD_BUSY; i++) { }       // (a card that hangs: the command fails, then again)
    R16(SD + 0x02) = R16(SD + 0x02) & ~3u;
    R16(SD + 0x08) = 0x100;                                            // stop command by the controller
    R16(SD + 0x0A) = (uint16_t)n; R16(SD + 0x26) = 512; R16(SD + 0x108) = (uint16_t)n; R16(SD + 0x104) = 512;
    st_clr(~0u);
    uint32_t arg = SH->sdhc ? sector : sector * 512;
    R16(SD + 0x04) = (uint16_t)arg; R16(SD + 0x06) = (uint16_t)(arg >> 16);
    R16(SD + 0x00) = (uint16_t)cmd;
}
extern void sec_in(uint32_t *d), sec_out(const uint32_t *s);
// One job at a time, a piece of a file per command. Each call of step() does a small part: it never waits.
enum { ST_NONE, ST_NEXT, ST_DATA, ST_END, ST_READY, ST_PAUSE };
static struct { uint32_t st, wr, sector, n, k, left, t, tries, c1, c2; const cardext_t *x; uint32_t nx; uint8_t *p, *q; } J;
static void job(const cardext_t *x, uint32_t nx, uint32_t sector, uint32_t n, uint8_t *p, uint32_t wr)
{
    J.x = x; J.nx = nx; J.sector = sector; J.n = n; J.p = p; J.wr = wr; J.tries = 0; J.c1 = J.c2 = 0xFFFF; J.st = ST_NEXT;
}
// Ends a transfer that hangs: stop command, then an empty data buffer. With old data in it the next command (the save, the note) gets no answer.
static void sd_stop(void)
{
    R16(SD + 0x08) = 1;
    R16(SD + 0x100) |= 0x400;
    for (uint32_t i = 0; i < 1024 && R16(SD + 0x100) & 0x100; i++) (void)R32(SD + 0x10C);
}
static uint32_t lost;                                                  // tests 907, 908: the card gives no data, once or for ever
static uint32_t has_busy;                                              // the status shows "card busy" (the console does, an emulator may not)
static void sd_step(void)
{
    uint32_t s = st();
    if ((J.st == ST_DATA || J.st == ST_END) && (s & ERRS)) {           // stop, a pause, the same piece again
        SH->errs++;
        // T363: go on at the sector that failed: the ones before it are given out already, nothing may write there again
        if (!J.wr) { uint32_t g = J.k - J.left; J.p += g * 512; J.sector += g; J.n -= g; }
        sd_stop(); J.t = 2000; J.st = ST_PAUSE;                        // T363: also empties the buffer (else the next command gets no answer)
        return;
    }
    switch (J.st) {
    case ST_PAUSE: if (!--J.t) { if (++J.tries > 20 && J.wr) J.n = 0; J.st = ST_NEXT; } return;
    case ST_NEXT: {
        if (!J.wr && SH->req != SH->cur) J.n = 0;                      // the ARM9 waits for another part of the ROM: the rest of this one is not needed now
        if (!J.n) {
            J.st = ST_NONE;
            if (SH->test && !SH->log_exts && !J.wr && SH->cur && SH->cur <= 1800) ((uint32_t *)CARD_TRACE)[(SH->cur - 1) * 4 + 2] = SH->vbl7 * 263 + R16(0x04000006);
            return;
        }
        uint32_t lo = 0, hi = J.nx;                                    // last piece that starts at or before the sector
        while (hi - lo > 1) { uint32_t m = (lo + hi) / 2; if (J.x[m].file <= J.sector) lo = m; else hi = m; }
        uint32_t o = J.sector - J.x[lo].file;
        if (!J.nx || o >= J.x[lo].n) {                                 // behind the end of the file
            if (!J.wr) { for (uint32_t *q = (uint32_t *)(void *)J.p, *e = q + J.n * 128; q < e;) *q++ = ~0u; SH->prog += J.n; }
            J.n = 0; J.st = ST_NONE; return;
        }
        J.k = J.x[lo].n - o < J.n ? J.x[lo].n - o : J.n;
        if (J.k > J.c1) J.k = J.c1;
        J.left = J.k; J.q = J.p;
        R16(SD + 0xD8) = 2; R16(SD + 0x100) = 0x402;                   // 32-bit FIFO on, cleared
        start(J.wr ? 0x2C19 : 0x3C12, J.x[lo].disk + o, J.k);          // CMD25 / CMD18
        J.st = ST_DATA; return;
    }
    case ST_DATA:
        if (J.wr) {
            if (R16(SD + 0x100) & 0x200) return;                       // not empty yet
            sec_out((const uint32_t *)(void *)J.q);
        } else {
            if (lost || !(R16(SD + 0x100) & 0x100)) return;
            sec_in((uint32_t *)(void *)J.q);
            if (st() & ERRS) return;                                   // T363: its checksum was wrong (known only after the data): the next call reads the piece again
            SH->prog++;
        }
        J.q += 512;
        if (!--J.left) J.st = ST_END;
        return;
    case ST_END: if ((s & (RESP_END | DATA_END)) == (RESP_END | DATA_END)) J.st = ST_READY; return;
    case ST_READY:
        if (J.wr && has_busy && !(s & CARD_READY)) return;             // the card still writes
        J.p += J.k * 512; J.sector += J.k; J.n -= J.k; J.c1 = J.c2; J.tries = 0; J.st = ST_NEXT; return;
    }
}
// ---- the save chip ----
static uint8_t buf[320], q[2048]; static uint32_t bn, rxn, qn, width, wel, sreg, raddr, cmd, open_; static uint32_t dirty[64], sv_time, held, flash;
#define SV ((uint8_t *)(uintptr_t)SH->sv_at)                          // T269: 512 KB or 1 MB (sv_mask), the loader sets it
static void put(uint32_t a, uint32_t v)
{
    a &= SH->sv_mask;
    sv_time = SH->vbl7;
    if (SV[a] != v) { SV[a] = (uint8_t)v; dirty[a >> 14] |= 1u << (a >> 9 & 31); }
}
static void program(const uint8_t *b, uint32_t n)
{
    uint32_t c = b[0], a = 0;
    for (uint32_t i = 1; i <= width; i++) a = a << 8 | b[i];
    if (width == 1) a |= (c & 8) << 5;
    for (uint32_t i = 1 + width; i < n; i++, a++) put(a, width == 3 && flash && c == 0x02 ? SV[a & SH->sv_mask] & b[i] : b[i]);   // T255: only a flash chip cannot set bits; a 128 KB EEPROM (also 24-bit addresses) can
}
static void set_width(uint32_t w)
{
    if (w < 1 || w > 3) return;                                        // from each read command: some games test other chips first (Spider-Man 3)
    width = w; SH->sv_width = w;
    for (uint32_t i = 0; i < qn;) { uint32_t n = q[i] | q[i + 1] << 8; program(q + i + 2, n); i += 2 + n; }   // writes from before the first read
    qn = 0;
}
static uint32_t rx(void)
{
    if (!rxn++) {
        cmd = buf[0];
        if (cmd == 0x03 || cmd == 0x0B) {
            set_width(bn == 5 ? 3 : bn - 1);
            raddr = 0;
            for (uint32_t i = 1; i <= width; i++) raddr = raddr << 8 | buf[i];
            if (width == 1) raddr |= (cmd & 8) << 5;
        }
    }
    if (cmd == 0x03 || cmd == 0x0B) return SV[raddr++ & (width == 1 ? 0x1FF : width == 2 ? 0xFFFF : SH->sv_mask)];
    if (cmd == 0x05) return sreg | wel << 1;
    if (cmd == 0x9F) return width == 3 && rxn <= 3 ? (rxn == 1 ? 0x20 : rxn == 2 ? 0x40 : SH->sv_mask > 0x7FFFF ? 0x14 : 0x13) : 0xFF;
    return 0xFF;
}
static void cs_end(void)
{
    uint32_t c = buf[0];
    static uint32_t nlog;
    if (width == 3 && ((c == 0x0A && bn > 4) || ((c == 0xD8 || c == 0xDB) && bn == 4))) flash = 1;   // T255: page write, erase: only a flash chip has them with 24-bit addresses
    if (SH->test && !SH->log_exts && bn && nlog < 2048) {                               // test: the first commands of the game to the save chip
        uint8_t *q8 = (uint8_t *)CARD_SPILOG + nlog++ * 16;
        *(uint16_t *)(void *)q8 = (uint16_t)bn; *(uint16_t *)(void *)(q8 + 2) = (uint16_t)rxn; q8[4] = (uint8_t)width;
        for (uint32_t i = 0; i < 8; i++) q8[5 + i] = i < bn ? buf[i] : 0;
    }
    if (bn && !rxn) {
        if (c == 0x06) wel = 1;
        else if (c == 0x04) wel = 0;
        else if (c == 0x01) { if (bn > 1) sreg = buf[1] & 0x8C; wel = 0; }
        else if ((c == 0x02 || c == 0x0A) && bn > 2) {
            SH->sv_page = bn;
            if (width) program(buf, bn);
            else if (qn + bn + 2 <= sizeof q) { q[qn] = (uint8_t)bn; q[qn + 1] = (uint8_t)(bn >> 8); for (uint32_t i = 0; i < bn; i++) q[qn + 2 + i] = buf[i]; qn += bn + 2; }
            wel = 0;
        } else if ((c == 0xD8 || c == 0xDB) && bn == 4) {
            set_width(3);
            uint32_t n = c == 0xD8 ? 0x10000 : 0x100, a = ((uint32_t)buf[1] << 16 | buf[2] << 8 | buf[3]) & ~(n - 1);
            for (uint32_t i = 0; i < n; i++) put(a + i, 0xFF);
            wel = 0;
        }
        SH->sv_cmds++;
    }
    bn = rxn = 0; open_ = 0;
}
static void tx(uint32_t v)
{
    open_ = 1;
    if (bn == sizeof buf) {                                            // FRAM: a write of any length
        set_width(2);
        if (width == 2) { program(buf, bn); uint32_t a = ((uint32_t)buf[1] << 8 | buf[2]) + bn - 3; buf[1] = (uint8_t)(a >> 8); buf[2] = (uint8_t)a; }
        bn = 3;
    }
    buf[bn++] = (uint8_t)v;
}
// Record of the SDK (from offset): bytes left after this one, source, destination, "all equal". kind 0 read, 1 write, 2 compare.
void spi_cb(uint8_t *rec, uint32_t k)
{
    uint32_t *p = (uint32_t *)(void *)(rec + (k >> 4)); uint32_t last = p[0] == 0;
    k &= 15;
    if (k == 1) tx(*(const uint8_t *)(uintptr_t)p[1]++);
    else if (k == 0) *(uint8_t *)(uintptr_t)p[2]++ = (uint8_t)rx();
    else {
        if (rx() != *(const uint8_t *)(uintptr_t)p[1]) { p[3] = 0; if (p[0] > 1) p[0] = 1; }
        p[1]++;
    }
    if (last) cs_end();
}
// Interrupts are off. 1: work left, call again; 0: nothing to do.
static uint32_t steps;
int step(void)
{
    static uint32_t lines;
    static uint32_t ready, note, tst;                                  // tst: a copy: this runs at each wake-up of the ARM7, and main RAM is the ARM9's
    steps++;
    R32(0x04000214) = 0x100000;                                   // see irq_tick()
    if (tst) {                                                    // test: pictures counted here too (no interrupts yet, or never)
        uint32_t v = R16(0x04000006);
        if (v < lines) SH->polls++;
        lines = v;
        if (SH->polls > tst + 600 && !leaving) leave();
    }
    if (J.st != ST_NONE) { sd_step(); return 1; }
    if (!(R32(0x04000210) & 0x10000)) R32(0x04000210) |= 0x10000;      // the ARM9's IPCSYNC interrupt ends the sleep
    if (!(R16(0x04000180) & 0x4000)) R16(0x04000180) |= 0x4000;
    uint32_t r = SH->req;
    if (!ready) { ready = 1; tst = SH->test; has_busy = st() & CARD_READY; R16(SD + 0x20) = 0xFFFF; R16(SD + 0x22) = 0xFFFF; }   // no SD interrupts: we look at the status
    uint32_t h = R32(0x0380FFFC);                                      // after the game's own soft reset: its new interrupt handler
    if (h && h != (uint32_t)(uintptr_t)irq7) {
        // Games with their own reset on the same keys reset again and again while they are held, most of the time without interrupts: count that time too.
        if (old7 && !(R16(0x04000130) & 0x30C)) held += 15;
        old7 = h; R32(0x0380FFFC) = (uint32_t)(uintptr_t)irq7;
    }
    if (R32(0x0380FFDC) != (uint32_t)(uintptr_t)crash7) R32(0x0380FFDC) = (uint32_t)(uintptr_t)crash7;
    static uint32_t once;
    if (tst == 901 && SH->polls > 300 && !once++) __asm__ volatile(".short 0xDE00");      // test of the crash way: an undefined instruction
    if (r != SH->cur) {
        if (SH->test && !SH->log_exts && r <= 1800) { uint32_t *q = (uint32_t *)CARD_TRACE + (r - 1) * 4; q[0] = SH->sector; q[1] = SH->vbl7 * 263 + R16(0x04000006); q[2] = 0; }
        SH->fin = SH->prog; SH->prog = 0; SH->cur = r;
        r = SH->count;
        job(SH->rom, SH->rom_exts, SH->sector, r & 0xFF, (uint8_t *)(uintptr_t)SH->dst, 0);
        J.c1 = r >> 8 & 0xFF; J.c2 = r >> 16;
        return 1;
    }
    if (tst && !SH->log_exts && SH->polls - note >= 60) { note = SH->polls; job(SH->sav, SH->sav_exts, 0, 1, (uint8_t *)CARD_SH, 1); return 1; }   // progress, once a second
    if (open_) return 0;
    for (uint32_t i = 0; i < 64; i++) {
        if (!dirty[i]) continue;
        uint32_t b = 0, n = 1;
        while (!(dirty[i] >> b & 1)) b++;
        while (b + n < 32 && (dirty[i] >> (b + n) & 1)) n++;
        dirty[i] &= ~((n == 32 ? ~0u : (1u << n) - 1) << b);
        if (i * 32 + b < SH->sav_sectors) job(SH->sav, SH->sav_exts, i * 32 + b, n, SV + (i * 32 + b) * 512, 1);
        SH->sv_flush++;
        return 1;
    }
    return 0;
}
// ---- the way out: L + R + START + SELECT for a second (test runs: after a number of pictures) ----
// Every wait here has a limit: the restart must come also when the SD card or the chip does not answer.
static void i2c_wait(void)
{
    for (volatile uint32_t d = 0; d < 20000 && (*(volatile uint8_t *)0x04004501 & 0x80); d++) { }
    for (volatile uint32_t d = 0; d < 500; d++) { }                    // the power chip is slow
}
static int i2c(uint32_t v, uint32_t c)
{
    i2c_wait(); *(volatile uint8_t *)0x04004500 = (uint8_t)v; *(volatile uint8_t *)0x04004501 = (uint8_t)c; i2c_wait();
    return *(volatile uint8_t *)0x04004501 & 0x10;
}
static void power(uint32_t reg, uint32_t v)
{
    for (uint32_t t = 0; t < 8; t++) {
        int ok = i2c(0x4A, 0xC2) && i2c(reg, 0xC0);
        if (ok) ok = i2c(v, 0xC0);
        *(volatile uint8_t *)0x04004501 = 0xC5; i2c_wait();             // this chip: the stop comes in an own step
        if (ok) return;
    }
}
// The other power chip (SPI, as on a DS) has a reset bit too: register 10h, bit 0 (GBATEK: works in DS mode).
static void spi_byte(uint32_t cnt, uint32_t v)
{
    for (uint32_t d = 0; d < 20000 && (R16(0x040001C0) & 0x80); d++) { }
    R16(0x040001C0) = (uint16_t)cnt; R16(0x040001C2) = (uint16_t)v;
    for (uint32_t d = 0; d < 20000 && (R16(0x040001C0) & 0x80); d++) { }
}
static void reset2(void)
{
    R16(0x040001C0) = 0;                                               // ends a transfer of the game
    spi_byte(0x8802, 0x10); spi_byte(0x8002, 1);                       // register 10h, write 1: reset
    for (volatile uint32_t d = 0; d < 200000; d++) { }
}
static void restart(void)
{
    // The restart keeps some of the game's hardware state: without this the boot program stops early after many games (Yoshi, Mario 64).
    R32(0x04000208) = 0; R32(0x04000210) = 0; R32(0x04000214) = ~0u; R32(0x04000218) = 0; R32(0x0400021C) = ~0u;
    for (uint32_t i = 0; i < 4; i++) { R32(0x040000B8 + i * 12) = 0; R32(0x0400411C + i * 28) = 0; R32(0x04000100 + i * 4) = 0; }
    for (uint32_t i = 0; i < 16; i++) R32(0x04000400 + i * 16) = 0;
    R16(0x04000508) = 0; R16(0x04000500) = 0; R16(0x04000180) = 0; R16(0x04000184) = 0xC408; R16(0x04000184) = 0;
    if (R32(CARD_BOOT) == 0x6F747541) for (uint32_t i = 0; i < 0x400; i += 4) R32(0x02000800 + i) = R32(CARD_BOOT + i);      // "Auto": back into OpenDSi
    for (;;) {
        for (uint32_t k = 0; k < 4; k++) {
            power(0x70, 1); power(0x11, 1);                            // the power chip restarts the console
            for (volatile uint32_t d = 0; d < 200000; d++) { }         // it needs some time: no new command in the meantime
        }
        reset2();                                                      // the second way
    }
}
static int drain(uint32_t frames)                                       // all SD work, at most some pictures long
{
    for (uint32_t l = R16(0x04000006), v; frames; l = v) { if (!step()) return 1; v = R16(0x04000006); if (v < l) frames--; }
    sd_stop(); J.st = ST_NONE;                                // the card hangs in a transfer: stop it, or the next command (the save, the note) fails too
    for (uint32_t i = 0; i < 100000 && !(R16(SD + 0x1C) & 4); i++) { }
    return 0;
}
static void put_file(uint32_t sector, uint32_t n, uint32_t p) { job(SH->sav, SH->sav_exts, sector, n, (uint8_t *)(uintptr_t)p, 1); drain(120); }
static void leave(void)
{
    if (leaving++) restart();                                          // the way out itself failed
    open_ = 0;
    drain(180);                                                        // the last SD work: also the save
    if (SH->test && !SH->log_exts) {
        SH->p3[0] = R32(0x04000210); SH->p3[1] = R32(0x04000214);
        put_file(0, 1, CARD_SH); put_file(1, 64, CARD_TRACE); put_file(65, CARD_SHOT_N / 512, CARD_SHOT);
    }
    if (SH->log_exts) {
        SH->p3[0] = R32(0x04000210); SH->p3[1] = R32(0x04000504);
        R16(0x040001C0) = 0; spi_byte(0x8802, 0x80); spi_byte(0x8002, 0); SH->p1[3] = 0x100 | (R16(0x040001C2) & 0xFF);     // the amplifier register as the game leaves it
        job(SH->log, SH->log_exts, 0, 1, (uint8_t *)CARD_SH, 1); drain(120);
        job(SH->log, SH->log_exts, 1, 128, (uint8_t *)CARD_TRACE, 1); drain(120);
    }
    SH->shot = 3;                                                      // the ARM9 clears its hardware (at its next picture interrupt; not if its interrupts are off)
    for (uint32_t l = R16(0x04000006), n = 6, v; n && SH->p0[1] != 3; l = v) { v = R16(0x04000006); if (v < l) n--; }
    restart();
}
static uint32_t pc7;                                                    // where the ARM7 program was at the last picture
static void box(uint32_t kind, uint32_t pc)                             // the note for the crash log, one time
{
    static cardext_t x;
    if (!SH->box || BOX->magic != BOX_MAGIC || BOX->state != 1) return;
    drain(60);
    BOX->state = 2; BOX->kind = kind; BOX->pc = pc; BOX->vbl7 = SH->vbl7; BOX->vbl9 = SH->vbl9; BOX->ie7 = R32(0x04000210); BOX->cur = SH->cur; BOX->req = SH->req; BOX->errs = SH->errs;
    BOX->free7[0] = R32(0x04000214) | R32(0x04000208) << 31; BOX->free7[1] = pc7; BOX->free7[2] = SH->sector; BOX->free7[3] = R16(0x04000184);
    x.disk = SH->box; x.n = 1;
    job(&x, 1, 0, 1, (uint8_t *)CARD_BOX, 1); drain(120);
}
__attribute__((used)) void crash(uint32_t lr) { SH->p1[0] = 0xDEAD7; SH->p1[1] = lr; J.st = ST_NONE; box(BOX_ARM7, lr); leave(); }
static uint32_t out;
// The game's ARM7 program waits for room in the message queue to the ARM9, with interrupts off: called again and again. No picture of the ARM9 for 10 s: the note; the keys that leave the game work.
__attribute__((used)) void full_tick(void)
{
    static uint32_t l, n, h, k9;
    uint32_t v = R16(0x04000006);
    if (out) return;
    step();
    if (SH->vbl9 != k9 || R16(0x04000136) & 0x80) { k9 = SH->vbl9; n = h = 0; }
    if (v < l) {
        SH->vbl7++;
        h = R16(0x04000130) & 0x30C ? 0 : h + 1;
        if (BOX->mark9 == BOX_MAGIC) { out = 1; box(BOX_ARM9, BOX->bios[3]); leave(); }
        if (++n == 600) box(BOX_STILL, SH->p0[2]);
        if (h >= 60 || (SH->test && n >= SH->test)) { out = 1; if (n >= 120) box(BOX_STILL, SH->p0[2]); leave(); }
    }
    l = v;
}
void irq_tick(const uint32_t *bios)
{
    static uint32_t want;
    R32(0x04000214) = 0x100000;                                        // "card pulled out": the games look at it and then stop for ever. The slot has nothing to do with this game
    if (out || SH->test == 902) return;                                // 902: test of the other way (the game's interrupts never come)
    if (!(R32(0x04000214) & R32(0x04000210) & 1)) return;
    if (SH->log_exts) {
        uint32_t *q = (uint32_t *)CARD_REC7 + (SH->vbl7 & (CARD_REC_N - 1)) * 4, on = 0;
        for (uint32_t i = 0; i < 16; i++) on |= R32(0x04000400 + i * 16) >> 31 << i;
        q[0] = bios[5]; q[1] = SH->cur << 16 | R16(0x04000006); q[2] = on << 16 | R16(0x04000500); q[3] = steps;
    }
    SH->vbl7++; pc7 = bios[5];
    static uint32_t v9, still;                                         // T253: does the ARM9 still take its picture interrupts? (not with the lid closed)
    if (BOX->mark9 == BOX_MAGIC) { out = 1; box(BOX_ARM9, BOX->bios[3]); leave(); }
    if (BOX->mark9 == BOX_WHITE) box(BOX_BLANK, SH->p0[2]);            // (one time: box() looks at the state)
    if (SH->vbl9 != v9 || R16(0x04000136) & 0x80) { v9 = SH->vbl9; still = 0; }
    else if (v9 && ++still == 600) box(BOX_STILL, SH->p0[2]);
    // The ARM9 is silent and the message queue to it is full: most games now wait in an interrupt handler for room, for ever, and nothing here would run again. So wait here:
    // the SD card goes on, after 10 s comes the note, and the keys that leave the game still work. When there is room again (a long load), the game goes on as before.
    if (still >= 2 && R16(0x04000184) & 2) {
        uint32_t l = R16(0x04000006), v, h = 0;
        while (R16(0x04000184) & 2) {
            step();
            v = R16(0x04000006);
            if (v < l) {
                h = R16(0x04000130) & 0x30C ? 0 : h + 1;
                SH->vbl7++;
                if (++still == 600) box(BOX_STILL, SH->p0[2]);
                if (h >= 60 || BOX->mark9 == BOX_MAGIC || (SH->test && still >= SH->test)) { out = 1; if (BOX->mark9 == BOX_MAGIC) box(BOX_ARM9, BOX->bios[3]); else if (still >= 120) box(BOX_STILL, SH->p0[2]); leave(); }
            }
            l = v;
        }
    }
    // The SD card gives no data for the request in work and no error either: after 2 s stop it and read the same piece again (before T253: a wait for ever). After 10 s a note.
    static uint32_t ls, ll, busy;
    if ((J.st != ST_DATA && J.st != ST_END) || J.sector != ls || J.left != ll) { ls = J.sector; ll = J.left; if (J.st == ST_NONE || J.st == ST_READY || J.left != J.k) busy = 0; }
    else if (++busy == (SH->test == 908 ? 360u : 600u)) box(BOX_CARD, SH->p0[2]);
    else if (busy % 120 == 30) for (uint32_t i = 0; i < 64; i++) step();     // (perhaps only the game never lets the ARM7 rest)
    else if (busy % 120 == 119) { SH->errs++; if (!J.wr) { uint32_t g = J.k - J.left; J.p += g * 512; J.sector += g; J.n -= g; } sd_stop(); J.t = 2000; J.st = ST_PAUSE; if (SH->test == 907) lost = 0; }
    if ((SH->test == 907 || SH->test == 908) && SH->vbl7 == 300) lost = 1;
    held = R16(0x04000130) & 0x30C ? 0 : held + 1;
    if (held >= 60 && !want) { want = 1; if (still >= 120) box(BOX_STILL, SH->p0[2]); }      // the player leaves a frozen game
    // The game writes its save just now: first let it finish (no write for half a second; at most 20 s: some games write all the time).
    if (want && ((SH->sv_flush == 0 && !sv_time) || SH->vbl7 - sv_time > 30 || ++want > 1200)) { out = 1; leave(); }
    if (SH->test && SH->vbl7 >= SH->test) {
        SH->shot = 1;
        if (SH->p0[0] == 2 || SH->vbl7 >= SH->test + 120) { out = 1; leave(); }
    }
}
// ---- ROMs with an encrypted secure area (as read from the card): GBATEK "KEY1". Done here, on the console: the key table is the one in its own DS BIOS.
// The BIOS does not let programs read it; its CRC function (swi 0Eh) can, and the CRC16 of one halfword (start value 0) can be calculated back.
static uint32_t KB[0x1048 / 4], KC[3];
static uint32_t bios16(uint32_t a)
{
    register uint32_t r0 __asm__("r0") = 0, r1 __asm__("r1") = a, r2 __asm__("r2") = 2;
    __asm__ volatile("swi 0x0E" : "+r"(r0), "+r"(r1), "+r"(r2) :: "r3", "memory", "cc");
    uint32_t c = r0 & 0xFFFF;
    for (uint32_t i = 0; i < 16; i++) c = c & 0x8000 ? ((c ^ 0xA001) << 1 | 1) & 0xFFFF : c << 1;
    return c;
}
static void key1(uint32_t *p, uint32_t dec)
{
    uint32_t y = p[0], x = p[1];
    for (uint32_t n = 0; n < 16; n++) {
        uint32_t z = KB[dec ? 17 - n : n] ^ x;
        x = KB[0x12 + (z >> 24)];
        x += KB[0x112 + (z >> 16 & 255)];
        x ^= KB[0x212 + (z >> 8 & 255)];
        x += KB[0x312 + (z & 255)];
        x ^= y; y = z;
    }
    p[0] = x ^ KB[dec ? 1 : 16]; p[1] = y ^ KB[dec ? 0 : 17];
}
static void apply(void)
{
    uint32_t s[2] = { 0, 0 };
    key1(KC + 1, 0); key1(KC, 0);
    for (uint32_t i = 0; i < 18; i++) { uint32_t v = KC[i & 1]; KB[i] ^= v << 24 | (v & 0xFF00) << 8 | (v >> 8 & 0xFF00) | v >> 24; }
    for (uint32_t i = 0; i < 0x1048 / 4; i += 2) { key1(s, 0); KB[i] = s[1]; KB[i + 1] = s[0]; }
}
static void keys(uint32_t id, uint32_t level)
{
    for (uint32_t i = 0; i < 0x1048 / 4; i++) KB[i] = bios16(0x30 + i * 4) | bios16(0x32 + i * 4) << 16;
    KC[0] = id; KC[1] = id / 2; KC[2] = id * 2;
    apply();
    if (level >= 2) apply();
    KC[1] *= 2; KC[2] /= 2;
    if (level >= 3) apply();
}
// NDSTEST 903: how long does the SD card need to start a read? Before the game starts: reads of 1-64 sectors at mixed places of the ROM file, and pieces of 16 that follow each other.
// Into the last 200 entries of the trace: {sectors | kind << 16, file sector, time to the first sector, time to the end} (timer 0: 1.91 us steps).
static void measure(void)
{
    uint32_t *q = (uint32_t *)CARD_TRACE + (2048 - 200) * 4, x = 12345, end = SH->rom[SH->rom_exts - 1].file + SH->rom[SH->rom_exts - 1].n, seqs = 0;
    R32(0x04000100) = 0;
    for (uint32_t i = 0; i < 200; i++, q += 4) {
        uint32_t kind = i >= 168, n = kind ? 16 : 1u << (i % 7), s;
        x = x * 1103515245u + 12345;
        s = kind ? (seqs += 16) + end / 2 : (x >> 8) % (end - 64);
        SH->prog = 0; job(SH->rom, SH->rom_exts, s, n, (uint8_t *)0x02400000, 0);
        R32(0x04000100) = 0; R32(0x04000100) = 0x810000;                 // timer 0: 33.5 MHz / 64
        uint32_t t1 = 0;
        while (J.st != ST_NONE) { sd_step(); if (!t1 && SH->prog) t1 = R16(0x04000100); }
        q[0] = n | kind << 16; q[1] = s; q[3] = R16(0x04000100); q[2] = t1;
    }
    R32(0x04000100) = 0; SH->prog = 0;
}
__attribute__((used)) void secure(void)                                // SH->p2: game code, address of the area; 0: nothing to do
{
    if (SH->test == 903) { R16(SD + 0x20) = 0xFFFF; R16(SD + 0x22) = 0xFFFF; measure(); }
    uint32_t *a = (uint32_t *)(uintptr_t)SH->p2[1];
    if (!SH->p2[0]) return;
    while (!SH->p0[2]) { }                                             // the ARM9 still copies the program
    keys(SH->p2[0], 2); key1(a, 1);
    keys(SH->p2[0], 3);
    for (uint32_t i = 0; i < 0x200; i += 2) key1(a + i, 1);
    if (a[0] != 0x72636E65 || a[1] != 0x6A624F79) leave();             // not "encryObj": a bad file; back to OpenDSi
    a[0] = a[1] = 0xE7FFDEFF;
}
