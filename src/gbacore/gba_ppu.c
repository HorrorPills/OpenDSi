// OpenDSi GBA core: frame renderer for diagnostics. Clean-room code.
// Renders one full frame from the current VRAM/PAL/OAM/I-O state (no
// per-scanline effects). Modes 0-5, text + affine BGs, normal + affine OBJ,
// priorities, BLDY brightness fades. No windows, no alpha blend yet.
//
// Speed: each line is built in a stack buffer and written once to the
// output (stride + OR mask, so the DS can render straight into VRAM).
// Text BGs decode one map entry per 8 pixels; affine BGs step the matrix
// incrementally; OAM is decoded once per frame.
#include <string.h>
#include "gba.h"

#if defined(ARM9) && defined(__NDS__)
#pragma GCC optimize("O3", "no-tree-loop-distribute-patterns")  // no memcpy/memset calls
#endif

#define W 240
#define H 160

static inline u16 pal16(const gba_t *g, u32 i) { return *(const u16a *)&g->pal[i * 2]; }

// Layer priority rule (same as before): a pixel with value p is written if
// p <= prio[x]. BG value = prio*2+1, OBJ value = prio*2. BGs draw 3..0,
// OBJs 127..0, so lower indexes win ties.
#define PUT(x, c, p) do { if ((p) <= prio[x]) { line[x] = (c); prio[x] = (u8)(p); } } while (0)

static void text_line(const gba_t *g, int bg, int y, u16 *line, u8 *prio, int p)
{
    u16 cnt = IO16(g, 0x08 + 2 * bg);
    int hofs = IO16(g, 0x10 + 4 * bg) & 0x1FF, vofs = IO16(g, 0x12 + 4 * bg) & 0x1FF;
    u32 cbase = ((cnt >> 2) & 3) * 0x4000, sbase = ((cnt >> 8) & 31) * 0x800;
    bool c256 = cnt & 0x80;
    int size = cnt >> 14;
    int wpx = (size & 1) ? 512 : 256, hpx = (size & 2) ? 512 : 256;
    int py = (y + vofs) & (hpx - 1);
    u32 row_sb = 0;
    if (py >= 256) { row_sb = (wpx == 512) ? 2 : 1; py -= 256; }
    const u8 *vram = g->vram;
    int x = 0;
    while (x < W) {
        int px = (x + hofs) & (wpx - 1);
        u32 sb = row_sb;
        int lpx = px;
        if (lpx >= 256) { sb += 1; lpx -= 256; }
        int run = 8 - (lpx & 7);                      // pixels left in this tile
        if (run > W - x) run = W - x;
        u32 se_addr = sbase + sb * 0x800 + ((py >> 3) * 32 + (lpx >> 3)) * 2;
        if (se_addr + 1 >= GBA_VRAM_SIZE) { x += run; continue; }
        u16 se = vram[se_addr] | vram[se_addr + 1] << 8;
        int tile = se & 0x3FF;
        int ty = (se & 0x800) ? 7 - (py & 7) : (py & 7);
        bool hf = se & 0x400;
        int tx0 = lpx & 7;
        if (c256) {
            u32 rowa = cbase + tile * 64 + ty * 8;
            for (int i = 0; i < run; i++, x++) {
                int tx = hf ? 7 - (tx0 + i) : tx0 + i;
                u32 a = rowa + tx;
                if (a >= 0x10000) continue;
                u32 ci = vram[a];
                if (ci) PUT(x, pal16(g, ci), p);
            }
        } else {
            u32 rowa = cbase + tile * 32 + ty * 4;
            u32 pb = (se >> 12) * 16;
            for (int i = 0; i < run; i++, x++) {
                int tx = hf ? 7 - (tx0 + i) : tx0 + i;
                u32 a = rowa + tx / 2;
                if (a >= 0x10000) continue;
                u32 ci = (vram[a] >> ((tx & 1) * 4)) & 15;
                if (ci) PUT(x, pal16(g, pb + ci), p);
            }
        }
    }
}

static void affine_line(const gba_t *g, int bg, int y, u16 *line, u8 *prio, int p)
{
    u16 cnt = IO16(g, 0x08 + 2 * bg);
    int o = bg == 2 ? 0x20 : 0x30;
    s16 pa = (s16)IO16(g, o), pb = (s16)IO16(g, o + 2), pc = (s16)IO16(g, o + 4), pd = (s16)IO16(g, o + 6);
    s32 rx = (s32)((*(const u32a *)&g->io[o + 8]) << 4) >> 4;
    s32 ry = (s32)((*(const u32a *)&g->io[o + 12]) << 4) >> 4;
    int size = 128 << (cnt >> 14);
    bool wrap = cnt & 0x2000;
    u32 cbase = ((cnt >> 2) & 3) * 0x4000, sbase = ((cnt >> 8) & 31) * 0x800;
    s32 sx = rx + pb * y, sy = ry + pd * y;           // x = 0
    const u8 *vram = g->vram;
    for (int x = 0; x < W; x++, sx += pa, sy += pc) {
        s32 tx = sx >> 8, ty = sy >> 8;
        if (wrap) { tx &= size - 1; ty &= size - 1; }
        else if (tx < 0 || ty < 0 || tx >= size || ty >= size) continue;
        u8 tile = vram[sbase + (ty >> 3) * (size >> 3) + (tx >> 3)];
        u8 ci = vram[(cbase + tile * 64 + (ty & 7) * 8 + (tx & 7)) & 0xFFFF];
        if (ci) PUT(x, pal16(g, ci), p);
    }
}

static const u8 obj_w[3][4] = { {8,16,32,64}, {16,32,32,64}, {8,8,16,32} };
static const u8 obj_h[3][4] = { {8,16,32,64}, {8,8,16,32}, {16,32,32,64} };

// One decoded OAM entry: 14 bytes (128 fit in the 4 KB scratch buffer).
// Affine objects keep the group index; parameters are read from OAM.
typedef struct {
    s16 ox, oy;
    u8 bw, bh, w, h;
    u16 tile;
    u8 pr, pb, flags, grp;           // flags: 1 c256, 2 affine, 4 hflip, 8 vflip
} obj_t;
_Static_assert(sizeof(obj_t) * 128 <= GBA_SCRATCH_SIZE, "OAM list");

static int decode_objs(const gba_t *g, obj_t *list)
{
    int n = 0;
    for (int i = 127; i >= 0; i--) {                    // draw order: 127 first
        u16 a0 = *(const u16a *)&g->oam[i * 8];
        u16 a1 = *(const u16a *)&g->oam[i * 8 + 2];
        u16 a2 = *(const u16a *)&g->oam[i * 8 + 4];
        bool aff = a0 & 0x100, dbl = aff && (a0 & 0x200);
        if (!aff && (a0 & 0x200)) continue;             // hidden
        int shape = a0 >> 14, sz = a1 >> 14;
        if (shape == 3) continue;
        obj_t *o = &list[n++];
        o->w = obj_w[shape][sz]; o->h = obj_h[shape][sz];
        o->bw = dbl ? 2 * o->w : o->w; o->bh = dbl ? 2 * o->h : o->h;
        int oy = a0 & 0xFF; if (oy >= 160) oy -= 256;
        int ox = a1 & 0x1FF; if (ox >= 240) ox -= 512;
        o->ox = (s16)ox; o->oy = (s16)oy;
        o->tile = a2 & 0x3FF; o->pr = (a2 >> 10) & 3; o->pb = a2 >> 12;
        o->flags = ((a0 & 0x2000) ? 1 : 0) | (aff ? 2 : 0) | ((a1 & 0x1000) ? 4 : 0) | ((a1 & 0x2000) ? 8 : 0);
        o->grp = (a1 >> 9) & 31;
    }
    return n;
}

static void obj_line(const gba_t *g, const obj_t *list, int n, int y, u16 *line, u8 *prio)
{
    bool map1d = IO16(g, 0) & 0x40;
    // v123: tile t is at 0x10000 + t * 32 in every mode; bitmap modes (3-5) only lose tiles 0-511 (under 0x14000).
    u32 obase = 0x10000, olo = (IO16(g, 0) & 7) >= 3 ? 0x14000 : 0x10000;
    const u8 *vram = g->vram;
    for (int k = 0; k < n; k++) {
        const obj_t *o = &list[k];
        if (y < o->oy || y >= o->oy + o->bh) continue;
        int w = o->w, h = o->h, p = o->pr * 2;
        bool c256 = o->flags & 1;
        int stride = c256 ? (map1d ? w / 4 : 32) : (map1d ? w / 8 : 32);
        u32 pal = c256 ? 256 : 256 + o->pb * 16;
        int x0 = o->ox < 0 ? -o->ox : 0;
        int x1 = o->bw; if (o->ox + x1 > W) x1 = W - o->ox;
        if (o->flags & 2) {
            const u8 *pm = &g->oam[o->grp * 32];
            s16 pa = *(const s16 *)(pm + 6), pbm = *(const s16 *)(pm + 14);
            s16 pc = *(const s16 *)(pm + 22), pd = *(const s16 *)(pm + 30);
            int cy = (y - o->oy) - o->bh / 2;
            for (int bx = x0; bx < x1; bx++) {
                int cx = bx - o->bw / 2;
                int sx = ((pa * cx + pbm * cy) >> 8) + w / 2;
                int sy = ((pc * cx + pd * cy) >> 8) + h / 2;
                if (sx < 0 || sy < 0 || sx >= w || sy >= h) continue;
                int t = c256 ? o->tile + (sy >> 3) * stride + (sx >> 3) * 2
                                : o->tile + (sy >> 3) * stride + (sx >> 3);
                u32 addr = obase + (t & 0x3FF) * 32;
                u32 ci = c256 ? vram[(addr + (sy & 7) * 8 + (sx & 7)) % GBA_VRAM_SIZE]
                                 : (vram[(addr + (sy & 7) * 4 + (sx & 7) / 2) % GBA_VRAM_SIZE] >> ((sx & 1) * 4)) & 15;
                if (ci && addr >= olo) PUT(o->ox + bx, pal16(g, pal + ci), p);
            }
        } else {
            int sy = y - o->oy;
            if (o->flags & 8) sy = h - 1 - sy;
            int rowt = o->tile + (sy >> 3) * stride;
            for (int bx = x0; bx < x1; bx++) {
                int sx = (o->flags & 4) ? w - 1 - bx : bx;
                int t = c256 ? rowt + (sx >> 3) * 2 : rowt + (sx >> 3);
                u32 addr = obase + (t & 0x3FF) * 32;
                u32 ci = c256 ? vram[(addr + (sy & 7) * 8 + (sx & 7)) % GBA_VRAM_SIZE]
                                 : (vram[(addr + (sy & 7) * 4 + (sx & 7) / 2) % GBA_VRAM_SIZE] >> ((sx & 1) * 4)) & 15;
                if (ci && addr >= olo) PUT(o->ox + bx, pal16(g, pal + ci), p);
            }
        }
    }
}

// fb: first pixel of line 0. stride: pixels per output line. or_mask: ORed
// into every pixel (0x8000 for the DS bitmap "opaque" bit, 0 on the host).
// Main RAM (ARM): runs once per frame; ITCM holds the CPU core and the
// block translator glue.
#if defined(ARM9) && defined(__NDS__)
__attribute__((target("arm")))
#endif
void gba_render(const gba_t *g, u16 *fb, int stride, u16 or_mask)
{
    u16 dc = IO16(g, 0);
    int mode = dc & 7;
    if (dc & 0x80) {                                    // forced blank: white
        u32 v = (u32)(0x7FFF | or_mask) * 0x10001u;
        for (int y = 0; y < H; y++) {
            u32 *d = (u32 *)(fb + y * stride);
            for (int x = 0; x < W / 2; x++) d[x] = v;
        }
        return;
    }
    obj_t *objs = (obj_t *)g->scratch;              // shared scratch (no static memory)
    int nobj = (dc & 0x1000) ? decode_objs(g, objs) : 0;
    u16 bc = IO16(g, 0x50);
    int eff = (bc >> 6) & 3, ey = IO16(g, 0x54) & 31;
    if (ey > 16) ey = 16;
    bool fade = (eff == 2 || eff == 3) && ey;
    u16 back = pal16(g, 0);
    for (int y = 0; y < H; y++) {
        u16 line[W] __attribute__((aligned(4)));
        u8 prio[W] __attribute__((aligned(4)));
        u32 b2 = back * 0x10001u;
        for (int x = 0; x < W / 2; x++) { ((u32 *)line)[x] = b2; ((u32 *)prio)[x / 2] = 0xFFFFFFFFu; }
        for (int bg = 3; bg >= 0; bg--) {
            if (!(dc & (0x100 << bg))) continue;
            int p = (IO16(g, 0x08 + 2 * bg) & 3) * 2 + 1;
            if (mode == 0 || (mode == 1 && bg < 2)) text_line(g, bg, y, line, prio, p);
            else if ((mode == 1 && bg == 2) || (mode == 2 && bg >= 2)) affine_line(g, bg, y, line, prio, p);
            else if (mode == 3 && bg == 2) {
                const u16 *s = (const u16 *)&g->vram[y * W * 2];
                for (int x = 0; x < W; x++) PUT(x, s[x], p);
            } else if (mode == 4 && bg == 2) {
                const u8 *s = &g->vram[((dc & 0x10) ? 0xA000 : 0) + y * W];
                for (int x = 0; x < W; x++) { u8 i = s[x]; if (i) PUT(x, pal16(g, i), p); }
            } else if (mode == 5 && bg == 2 && y < 128) {
                const u16 *s = (const u16 *)&g->vram[((dc & 0x10) ? 0xA000 : 0) + y * 160 * 2];
                for (int x = 0; x < 160; x++) PUT(x, s[x], p);
            }
        }
        if (nobj) obj_line(g, objs, nobj, y, line, prio);
        u16 *d = fb + y * stride;
        if (fade) {
            for (int x = 0; x < W; x++) {
                u16 c = line[x];
                int r = c & 31, gg = (c >> 5) & 31, b = (c >> 10) & 31;
                if (eff == 2) { r += (31 - r) * ey / 16; gg += (31 - gg) * ey / 16; b += (31 - b) * ey / 16; }
                else { r -= r * ey / 16; gg -= gg * ey / 16; b -= b * ey / 16; }
                d[x] = (u16)(r | gg << 5 | b << 10) | or_mask;
            }
        } else {
            u32 m = (u32)or_mask * 0x10001u;
            u32 *dw = (u32 *)d;
            for (int x = 0; x < W / 2; x++) dw[x] = ((u32 *)line)[x] | m;
        }
    }
}
