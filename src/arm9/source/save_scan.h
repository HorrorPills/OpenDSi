// Save-type and clock-library tag scan of one ROM block (clean-room).
// Included by gba.c and by the Mac test src/tools/tests/savescan_test.c.
// Every tag ends in "_V": save_us finds each '_' a word at a time (T187: the
// memchr of the C library takes one byte at a time), then the name before "_V"
// is compared. Same result as testing every byte position.
// Tags cannot overlap at different start positions, so the first anchor in
// address order is the first tag in address order.
#ifndef SAVE_SCAN_H
#define SAVE_SCAN_H
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

typedef struct { const char *tag; const char *type; uint32_t bytes; } save_sig_t;

// Library ID strings in commercial and decomp ROMs (order: first match at one position wins).
#if defined(__arm__)
#define SAVE_FAST __attribute__((noinline, target("arm"), optimize("O2")))
#else
#define SAVE_FAST
#endif
typedef uint32_t __attribute__((may_alias)) save_w32;
// The next '_' in buf[i..len), or len. buf: word aligned.
SAVE_FAST static size_t save_us(const uint8_t *buf, size_t i, size_t len)
{
    while (i < len && (i & 3)) { if (buf[i] == '_') return i; i++; }
    const save_w32 *w = (const save_w32 *)(const void *)(buf + i), *e = (const save_w32 *)(const void *)(buf + (len & ~(size_t)3));
    while (w < e) {
        uint32_t x = *w ^ 0x5F5F5F5Fu;                       // a zero byte: '_'
        if ((x - 0x01010101u) & ~x & 0x80808080u) break;
        w++;
    }
    if ((const uint8_t *)w > buf + i) i = (size_t)((const uint8_t *)w - buf);
    while (i < len && buf[i] != '_') i++;
    return i;
}
// gba_sram_patch (gba_mem.c, T137) a word at a time: lsrs r0, r0, #13; movs r1, #0xE0; lsls r1, r1, #20; adds r1, r0, r1.
SAVE_FAST static bool save_patch(const uint8_t *buf, size_t len)
{
    typedef uint16_t __attribute__((may_alias)) h16;
    const save_w32 *w0 = (const save_w32 *)(const void *)buf, *w = w0, *e = w0 + len / 4;
    const h16 *h = (const h16 *)(const void *)buf;
    for (;;) {
        for (; w < e; w++) { uint32_t x = *w ^ 0x18411841u; if ((x - 0x00010001u) & ~x & 0x80008000u) break; }
        size_t i = (size_t)(w - w0) * 2, m = w < e ? i + 2 : len / 2;
        for (; i < m; i++)
            if (i >= 3 && h[i] == 0x1841 && h[i - 1] == 0x0509 && h[i - 2] == 0x21E0 && h[i - 3] == 0x0B40) return true;
        if (w >= e) return false;
        w++;
    }
}
static const save_sig_t save_sigs[] = {
    { "EEPROM_V",   "EEPROM",    8192 },   // 512 B or 8 KB; size needs runtime probe
    { "SRAM_F_V",   "SRAM/FRAM", 32768 },
    { "SRAM_V",     "SRAM",      32768 },
    { "FLASH1M_V",  "FLASH",     131072 },
    { "FLASH512_V", "FLASH",     65536 },
    { "FLASH_V",    "FLASH",     65536 },
};
#define SAVE_NSIGS (sizeof(save_sigs) / sizeof(save_sigs[0]))

typedef struct {
    bool found, rtc;
    int sig;                     // index in save_sigs
    uint32_t pos;                // tag start in the block
} save_hit_t;

// One block buf[0..len). Save tags start at i with i + 12 <= len, the clock
// tag at i with i + 8 <= len (the caller keeps 16 bytes of overlap).
// Looks for a save tag only while !h->found; for the clock tag only while !h->rtc.
static void save_scan_block(const uint8_t *buf, size_t len, save_hit_t *h)
{
    for (size_t u = 0; !h->found || !h->rtc; u++) {
        u = save_us(buf, u, len);       // '_' at u: "_V" ends a tag
        if (u >= len) break;
        if (u + 1 >= len || buf[u + 1] != 'V') continue;
        if (!h->found) {
            for (int k = 0; k < (int)SAVE_NSIGS; k++) {
                size_t L = strlen(save_sigs[k].tag);
                if (u + 2 < L) continue;
                size_t i = u + 2 - L;   // start of this tag
                if (i + 12 <= len && !memcmp(buf + i, save_sigs[k].tag, L)) {
                    h->found = true; h->sig = k; h->pos = (uint32_t)i;
                    break;
                }
            }
        }
        if (!h->rtc && u >= 6 && u - 6 + 8 <= len && !memcmp(buf + u - 6, "SIIRTC_V", 8))
            h->rtc = true;
    }
}
#endif
