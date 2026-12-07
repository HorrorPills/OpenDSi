// OpenDSi per-line effects test ROM (own code): five scenes of 120 frames,
// each a per-line effect games use, on a striped and checkered picture so
// each effect is plain to see. Compare the DSi screen (DEV SHOTS) with the
// probe's per-line reference picture (SNAP=frame -> frame_N_ln.png).
//   0  wave: HBlank DMA to BG0HOFS (sine table)
//   1  HBlank IRQ writes BG0VOFS (stretch)
//   2  window 0 per line (a circle, as the Flash field move)
//   3  BLDY per line (a fade gradient)
//   4  mode 1 BG2 affine per line (a "mode 7" floor: PA, PC and the reference point per line)
#include <stdint.h>
typedef uint8_t u8; typedef uint16_t u16; typedef uint32_t u32;
typedef int16_t s16; typedef int32_t s32;
typedef volatile u16 vu16; typedef volatile u32 vu32;
#define REG16(a) (*(vu16 *)(a))
#define REG32(a) (*(vu32 *)(a))
#define DISPCNT REG16(0x04000000)
#define DISPSTAT REG16(0x04000004)
#define VCOUNT REG16(0x04000006)
#define IE REG16(0x04000200)
#define IME REG16(0x04000208)
#define DMASAD(n) REG32(0x040000B0 + 12 * (n))
#define DMADAD(n) REG32(0x040000B4 + 12 * (n))
#define DMACNT(n) REG32(0x040000B8 + 12 * (n))
#define PAL ((vu16 *)0x05000000)
#define VRAM ((vu16 *)0x06000000)

static volatile u32 frame, scene;
static u16 hofs[160], win[160], bldy[160];
static struct { s16 pa, pb, pc, pd; s32 x, y; } aff[160];

static const s16 sin64[64] = {   // 64 * sin(2 pi i / 64)
    0, 6, 12, 18, 24, 30, 35, 40, 45, 49, 53, 56, 59, 61, 62, 63, 64, 63, 62, 61, 59, 56, 53, 49, 45, 40, 35, 30, 24, 18, 12, 6,
    0, -6, -12, -18, -24, -30, -35, -40, -45, -49, -53, -56, -59, -61, -62, -63, -64, -63, -62, -61, -59, -56, -53, -49, -45, -40, -35, -30, -24, -18, -12, -6 };

void irq_c(u32 flags)
{
    if (flags & 1) frame++;
    if ((flags & 2) && scene == 1) {    // HBlank: the next line's vertical scroll
        u32 v = VCOUNT;
        REG16(0x04000012) = (u16)((v * 3 / 4 + frame) & 0x1FF);
    }
}

static void vblank_wait(void) { __asm__ volatile("swi 0x05" ::: "r0", "r1", "r2", "r3", "memory"); }

static void hdma(int n, const void *src, u32 dst, u32 units, int word)
{
    DMACNT(n) = 0;
    DMASAD(n) = (u32)src;
    DMADAD(n) = dst;
    DMACNT(n) = 0x80000000u | 0x20000000u | 0x02000000u | 0x00600000u | (word ? 0x04000000u : 0) | units;   // enable, HBlank, repeat, dest reload
}

static u32 isqrt(u32 v) { u32 r = 0; while ((r + 1) * (r + 1) <= v) r++; return r; }

int main(void)
{
    // palette: 0 dark blue, 1 white, 2 red, 3 green, 4 yellow
    PAL[0] = 0x2800; PAL[1] = 0x7FFF; PAL[2] = 0x001F; PAL[3] = 0x03E0; PAL[4] = 0x03FF;
    // 4bpp tiles at char base 0: tile 1 vertical stripes, tile 2 checker, tile 3 solid
    for (int r = 0; r < 8; r++) {
        VRAM[16 + 2 * r] = 0x1122; VRAM[16 + 2 * r + 1] = 0x3344;       // stripes 2,2,1,1,4,4,3,3
        u16 c = (r & 4) ? 0x2222 : 0x1111;
        VRAM[32 + 2 * r] = c; VRAM[32 + 2 * r + 1] = (u16)(c ^ 0x3333);
        VRAM[48 + 2 * r] = 0x1111; VRAM[48 + 2 * r + 1] = 0x1111;
    }
    // BG0 map at screen base 31 (0x0600F800): stripes with a checker band
    vu16 *map = VRAM + 0xF800 / 2;
    for (int y = 0; y < 32; y++)
        for (int x = 0; x < 32; x++) map[y * 32 + x] = (y % 6 == 0 || x % 8 == 0) ? 2 : 1;
    // 8bpp affine tiles for BG2 (mode 1) at char base 1 (0x06004000), map at screen base 30 (0x0600F000, 32x32 tiles)
    vu16 *at = VRAM + 0x4000 / 2;
    for (int t = 0; t < 2; t++)
        for (int i = 0; i < 32; i++) at[t * 32 + i] = t ? 0x0404 : 0x0303;          // tile 0 green, tile 1 yellow
    vu16 *am = VRAM + 0xF000 / 2;
    for (int y = 0; y < 32; y++)
        for (int x = 0; x < 16; x++) am[y * 16 + x] = (u16)(((x ^ y) & 1) ? 0x0101 : 0x0000);
    REG16(0x04000008) = (31 << 8);                      // BG0CNT: 4bpp, char 0, screen 31
    REG16(0x0400000C) = (1 << 2) | (30 << 8) | (1 << 14) | (1 << 13);   // BG2CNT: char 1, screen 30, 256x256, wrap
    for (int i = 0; i < 160; i++) {
        s32 r = 60 - (i > 80 ? i - 80 : 80 - i);        // circle: half width at line i (radius 60 around line 80)
        u32 hw = r > 0 ? isqrt((u32)(60 * 60 - (80 - i) * (80 - i))) : 0;
        win[i] = hw ? (u16)((120 - hw) << 8 | (120 + hw)) : 0;
        bldy[i] = (u16)(i * 17 / 160);
        s32 z = 2048 * 16 / (i + 16);                   // floor: farther lines are wider
        aff[i].pa = (s16)(z >> 4); aff[i].pb = 0; aff[i].pc = 0; aff[i].pd = 256;
        aff[i].x = -120 * (z >> 4); aff[i].y = (s32)(z * 8);
    }
    DISPSTAT = 0x0008;
    IE = 1;
    IME = 1;
    for (;;) {
        vblank_wait();
        u32 s = frame / 120;
        if (s > 4) s = 4;
        if (s != scene || frame == 1) {                 // scene setup
            scene = s;
            DMACNT(0) = 0; DMACNT(1) = 0;
            DISPSTAT = (u16)(s == 1 ? 0x0018 : 0x0008);
            IE = (u16)(s == 1 ? 3 : 1);
            REG16(0x04000010) = 0; REG16(0x04000012) = 0;
            REG16(0x04000050) = 0; REG16(0x04000054) = 0;
            DISPCNT = s == 4 ? (1 | (1 << 10)) : s == 2 ? ((1 << 8) | (1 << 13)) : (1 << 8);
            if (s == 2) { REG16(0x04000044) = 20 << 8 | 140; REG16(0x04000048) = 0x0001; REG16(0x0400004A) = 0x0000; }
            if (s == 3) REG16(0x04000050) = 0x00C1;     // BG0 + backdrop: brightness down
        }
        // the effect tables, moving each frame; the first line's value now (HBlank DMA feeds lines 1-159)
        if (s == 0) {
            for (int i = 0; i < 160; i++) hofs[i] = (u16)(sin64[(i * 2 + frame) & 63] / 4 & 0x1FF);
            REG16(0x04000010) = hofs[0];
            hdma(0, &hofs[1], 0x04000010, 1, 0);
        } else if (s == 1) {
            REG16(0x04000012) = (u16)(frame & 0x1FF);
        } else if (s == 2) {
            REG16(0x04000040) = win[0];
            hdma(0, &win[1], 0x04000040, 1, 0);
        } else if (s == 3) {
            for (int i = 0; i < 160; i++) bldy[i] = (u16)(((i + frame) & 127) * 17 / 128);
            REG16(0x04000054) = bldy[0];
            hdma(0, &bldy[1], 0x04000054, 1, 0);
        } else {
            for (int i = 0; i < 160; i++) aff[i].y = (s32)((2048 * 16 / (i + 16)) * 8 + (s32)frame * 256);
            vu32 *a = (vu32 *)0x04000020;
            const u32 *f = (const u32 *)&aff[0];
            for (int k = 0; k < 4; k++) a[k] = f[k];
            hdma(0, &aff[1], 0x04000020, 4, 1);
        }
    }
}
