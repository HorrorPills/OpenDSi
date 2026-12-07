// OpenDSi stress ROM (own code): the workloads of modern GBA romhacks, one
// phase of 600 frames each, deterministic (no input). Built as Thumb with a
// modern GCC, like decomp and CFRU hacks. The emulator's state checksum at
// the end compares the DSi build with the Mac reference; the per-window fps
// on the DSi shows each workload's cost.
#include <stdint.h>

typedef uint8_t u8; typedef uint16_t u16; typedef uint32_t u32;
typedef int8_t s8; typedef int16_t s16; typedef int32_t s32;
typedef volatile u8 vu8; typedef volatile u16 vu16; typedef volatile u32 vu32;

#define REG16(a) (*(vu16 *)(a))
#define REG32(a) (*(vu32 *)(a))
#define DISPCNT  REG16(0x04000000)
#define DISPSTAT REG16(0x04000004)
#define VCOUNT   REG16(0x04000006)
#define BG0CNT   REG16(0x04000008)
#define BG0HOFS  REG16(0x04000010)
#define SOUNDCNT_H REG16(0x04000082)
#define SOUNDCNT_X REG16(0x04000084)
#define IE  REG16(0x04000200)
#define IF  REG16(0x04000202)
#define WAITCNT REG16(0x04000204)
#define IME REG16(0x04000208)
#define TMCNT_L(n) REG16(0x04000100 + 4 * (n))
#define TMCNT_H(n) REG16(0x04000102 + 4 * (n))
#define DMASAD(n) REG32(0x040000B0 + 12 * (n))
#define DMADAD(n) REG32(0x040000B4 + 12 * (n))
#define DMACNT(n) REG32(0x040000B8 + 12 * (n))
#define FLASH ((vu8 *)0x0E000000)
#define FRAMES_PER_PHASE 600

struct chan { const s8 *data; u32 pos, step, lenfx; s32 vol; };
void mix_plain(struct chan *c, s32 *acc, int n);
void mix_patched(struct chan *c, s32 *acc, int n, int mode);
u32 arm_leaf(u32 a, u32 b);
u8 flash_read(const vu8 *p);

static volatile u32 frame;              // VBlank count (IRQ)
static volatile u32 cur_work;           // workload of the current phase
static u32 phase_start;                 // first frame of the current phase

// The phase plan: one workload per 600-frame phase. mkplan.py patches the
// list (after the tag) to make single-workload ROMs for profiling.
enum { W_LOGIC, W_MIX, W_MIXSMC, W_CALLS, W_HBLIRQ, W_DMA, W_FLASH, W_ALL, W_END = 0xFF };
__attribute__((used, aligned(4))) static const struct { char tag[8]; u8 list[8]; } plan = {
    { 'O', 'D', 'S', 'I', 'P', 'L', 'A', 'N' },
    { W_LOGIC, W_MIX, W_MIXSMC, W_CALLS, W_HBLIRQ, W_DMA, W_FLASH, W_ALL },
};
static volatile u32 hblanks;
static volatile u32 tm2_irqs;
static u32 seed = 12345, checksum;
static u16 scroll_tab[160];             // HBlank DMA source

static u32 rnd(void) { seed = seed * 1103515245u + 12345u; return seed >> 8; }

// ---------------------------------------------------------------- IRQ ----
void irq_c(u32 flags)
{
    if (flags & 1) frame++;
    if (flags & 2) { hblanks++; BG0HOFS = (u16)(VCOUNT + frame); }   // a per-line scroll effect
    if (flags & 0x20) tm2_irqs++;       // timer 2: the Flash timeout (never reached here)
}

static void vblank_wait(void) { __asm__ volatile("swi 0x05" ::: "r0", "r1", "r2", "r3", "memory"); }

static void cpu_fast_set(const void *src, void *dst, u32 words_ctrl)
{
    register const void *r0 __asm__("r0") = src;
    register void *r1 __asm__("r1") = dst;
    register u32 r2 __asm__("r2") = words_ctrl;
    __asm__ volatile("swi 0x0C" : "+r"(r0), "+r"(r1), "+r"(r2) :: "r3", "memory");
}

// --------------------------------------------------------- W1: logic ----
typedef struct { s32 x, y, vx, vy; u16 hp, kind; u32 state; } obj_t;
#define NOBJ 96
static obj_t objs[NOBJ] __attribute__((section(".ewram")));
static u8 order[NOBJ];

static int upd_walk(obj_t *o) { o->x += o->vx; if (o->x < 0 || o->x > 4000) o->vx = -o->vx; return o->x & 7; }
static int upd_fly(obj_t *o) { o->y += o->vy; o->vy += (o->y > 2000) ? -1 : 1; return o->y & 3; }
static int upd_idle(obj_t *o) { o->state = o->state * 33 + o->hp; return (int)(o->state >> 29); }
static int upd_chase(obj_t *o)
{
    obj_t *t = &objs[(o->state + 1) % NOBJ];
    o->vx = (t->x > o->x) ? 3 : -3; o->vy = (t->y > o->y) ? 2 : -2;
    o->x += o->vx; o->y += o->vy;
    return (o->x ^ o->y) & 15;
}
static int (*const updaters[4])(obj_t *) = { upd_walk, upd_fly, upd_idle, upd_chase };

// A small bytecode interpreter, like the script engines of the games.
static const u8 script[] = { 1, 5, 2, 3, 1, 7, 4, 2, 6, 1, 3, 9, 5, 0, 2, 8, 7, 1, 4, 4, 6, 3, 0, 0 };
static u32 run_script(u32 a)
{
    u32 acc = a, pc = 0, steps = 0;
    while (steps++ < 400) {
        u8 op = script[pc], arg = script[pc + 1];
        switch (op) {
        case 0: pc = 0; acc ^= steps; break;
        case 1: acc += arg; pc += 2; break;
        case 2: acc *= arg + 1; pc += 2; break;
        case 3: acc ^= acc >> arg; pc += 2; break;
        case 4: acc -= arg * 3; pc += 2; break;
        case 5: acc = (acc << arg) | (acc >> (32 - arg)); pc += 2; break;
        case 6: if (acc & 1) pc += 2; else pc += 4; break;
        case 7: acc += objs[arg % NOBJ].x; pc += 2; break;
        case 8: acc = ~acc; pc += 2; break;
        default: acc += 1; pc += 2; break;
        }
        if (pc >= sizeof(script) - 1) pc = 0;
    }
    return acc;
}

static void w1_logic(void)
{
    u32 s = 0;
    for (int i = 0; i < NOBJ; i++) s += (u32)updaters[objs[i].kind & 3](&objs[i]);
    for (int i = 1; i < NOBJ; i++) {    // insertion sort of the draw order by y
        u8 v = order[i]; int j = i - 1;
        while (j >= 0 && objs[order[j]].y > objs[v].y) { order[j + 1] = order[j]; j--; }
        order[j + 1] = v;
    }
    for (int i = 0; i < NOBJ; i += 4)   // collisions (a part of the pairs)
        for (int j = i + 1; j < NOBJ; j += 3) {
            s32 dx = objs[i].x - objs[j].x, dy = objs[i].y - objs[j].y;
            if (dx * dx + dy * dy < 400) { objs[i].hp--; objs[j].hp++; }
        }
    s += run_script(s);
    s += run_script(s ^ frame);
    checksum = checksum * 31 + s;
}

// -------------------------------------------------------- W2/W3: mixer ----
#define NCH 8
#define NSAMP 224                       // about 13379 Hz / 59.73
static s8 wave[NCH][256];               // looped 8-bit samples (built at start)
static struct chan chans[NCH];
static s32 acc[NSAMP] __attribute__((section(".ewram")));
static s8 fifo_buf[2][NSAMP] __attribute__((aligned(4)));

static void mixer_frame(int patched)
{
    for (int i = 0; i < NSAMP; i++) acc[i] = 0;
    for (int c = 0; c < NCH; c++) {
        if (patched) mix_patched(&chans[c], acc, NSAMP, c % 3);
        else mix_plain(&chans[c], acc, NSAMP);
    }
    s8 *out = fifo_buf[frame & 1];
    for (int i = 0; i < NSAMP; i++) {
        s32 v = acc[i] >> 9;
        out[i] = (s8)(v > 127 ? 127 : v < -128 ? -128 : v);
    }
    checksum += (u32)acc[frame % NSAMP];
}

static void sound_start(void)
{
    SOUNDCNT_X = 0x80;                  // master on
    SOUNDCNT_H = 0x0B0E;                // Direct Sound A: full volume, both sides, timer 0, FIFO reset
    DMASAD(1) = (u32)fifo_buf[0];
    DMADAD(1) = 0x040000A0;             // FIFO A
    DMACNT(1) = 0xB6400000u;            // enable, sound FIFO timing, repeat, 32-bit, dest fixed
    TMCNT_L(0) = (u16)(65536 - 1254);   // 16.78 MHz / 1254 = ~13379 Hz
    TMCNT_H(0) = 0x80;
}

// ------------------------------------------------- W4: mode switches ----
static void w4_calls(void)
{
    u32 a = frame, b = 0x9E3779B9u;
    for (int i = 0; i < 3000; i++) { a = arm_leaf(a, b); b += a; }   // Thumb -> ARM -> Thumb each time
    checksum ^= a;
}

// ---------------------------------------------------------- W5: DMA ----
static const u32 rom_tiles[4096] = { 1 };   // 16 KB of ROM data (DMA source)
static void w5_dma(void)
{
    for (int i = 0; i < 160; i++) scroll_tab[i] = (u16)((i * 3 + frame) & 0x1FF);
    // HBlank DMA0: one scroll value per line into BG0HOFS (repeat, 16-bit, source increment, dest fixed)
    DMACNT(0) = 0;
    DMASAD(0) = (u32)scroll_tab;
    DMADAD(0) = 0x04000010;
    DMACNT(0) = 0xA2400001u;
    for (int k = 0; k < 4; k++) {       // DMA3: 4 x 4 KB ROM -> VRAM, immediate, 32-bit
        DMASAD(3) = (u32)&rom_tiles[k * 1024];
        DMADAD(3) = 0x06000000 + 0x1000 * (u32)k;
        DMACNT(3) = 0x84000000u | 1024;
        while (DMACNT(3) & 0x80000000u) {}
    }
    static u32 fill_word = 0;
    fill_word += 0x01010101u;
    cpu_fast_set(&fill_word, (void *)0x06008000, 2048 | (1u << 24));   // BIOS fill 8 KB
    checksum += REG32(0x06000000 + (frame & 0x3FFC));
}

// ------------------------------------------------------ W6: Flash save ----
static u8 save_src[4096] __attribute__((section(".ewram")));
static void flash_cmd(u8 c) { FLASH[0x5555] = 0xAA; FLASH[0x2AAA] = 0x55; FLASH[0x5555] = c; }
static u8 (*volatile flash_read_p)(const vu8 *) = flash_read;   // called through a pointer (bx), as the library does

static int flash_wait(const vu8 *p, u8 want)
{
    // timer 2 as a timeout with its IRQ (reload 0xFFBD, prescaler 256), as the save library
    IME = 0;
    TMCNT_H(2) = 0;
    IE |= 0x20;
    TMCNT_L(2) = 0xFFBD;
    TMCNT_H(2) = 0xC2;
    IF = 0x20;
    IME = 1;
    int ok = 0;
    for (int tries = 0; tries < 1000; tries++)
        if (flash_read_p(p) == want) { ok = 1; break; }
    IME = 0;
    TMCNT_L(2) = 0;
    TMCNT_H(2) = 0;
    IE &= (u16)~0x20;
    IME = 1;
    return ok;
}

static void w6_save(void)
{
    u32 f = frame - phase_start;
    u32 sector = (f / 1) & 15;          // 16 sectors of 4 KB in bank 0, one per frame
    vu8 *base = FLASH + sector * 4096;
    for (int i = 0; i < 4096; i++) save_src[i] = (u8)(i * 7 + f);
    u16 w = WAITCNT;
    WAITCNT = (u16)((w & ~3u) | 3);     // Flash wait states (the library writes WAITCNT per sector)
    flash_cmd(0x80);
    FLASH[0x5555] = 0xAA; FLASH[0x2AAA] = 0x55; base[0] = 0x30;      // sector erase
    flash_wait(base, 0xFF);
    for (int i = 0; i < 4096; i++) {    // program bytes
        flash_cmd(0xA0);
        base[i] = save_src[i];
        flash_wait(base + i, save_src[i]);
    }
    WAITCNT = w;
    checksum += flash_read(base + (f & 4095));
}

// ----------------------------------------------------------------- main ----
int main(void)
{
    for (int i = 0; i < NOBJ; i++) {
        objs[i].x = (s32)(rnd() % 4000); objs[i].y = (s32)(rnd() % 4000);
        objs[i].vx = (s32)(rnd() % 7) - 3; objs[i].vy = (s32)(rnd() % 5) - 2;
        objs[i].hp = (u16)(rnd() & 255); objs[i].kind = (u16)(rnd() & 3); objs[i].state = rnd();
        order[i] = (u8)i;
    }
    for (int c = 0; c < NCH; c++) {
        for (int i = 0; i < 256; i++) wave[c][i] = (s8)((int)(rnd() & 255) - 128);
        chans[c].data = wave[c]; chans[c].pos = 0;
        chans[c].step = 0x600 + 0x123 * (u32)c; chans[c].lenfx = 255u << 12;
        chans[c].vol = 8 + c * 3;
    }
    WAITCNT = 0x4014;                   // as FireRed: WS0 3/1, prefetch on, SRAM 4 cycles (the save code changes it)
    DISPCNT = 0x0100;                   // mode 0, BG0
    BG0CNT = 0x0000;
    DISPSTAT = 0x0008;                  // VBlank IRQ (HBlank IRQ only in the W_HBLIRQ phase)
    IE = 0x0001;
    cur_work = 0xFF;
    IME = 1;
    sound_start();
    for (;;) {
        vblank_wait();
        u32 p = frame / FRAMES_PER_PHASE;
        if (p > 7) p = 7;
        const volatile u8 *lst = plan.list;
        u32 w = lst[p];
        if (w == W_END) { while (p && lst[p] == W_END) p--; w = lst[p]; }
        if (w != cur_work || frame == 0) {   // phase change: set the IRQ sources of the workload
            cur_work = w;
            phase_start = frame;
            DMACNT(0) = 0;
            IE = (u16)((IE & ~2u) | (w == W_HBLIRQ ? 2 : 0));
            DISPSTAT = (u16)((DISPSTAT & ~0x10u) | (w == W_HBLIRQ ? 0x10 : 0));
        }
        switch (w) {
        case W_LOGIC: w1_logic(); w1_logic(); break;
        case W_MIX: mixer_frame(0); mixer_frame(0); break;
        case W_MIXSMC: mixer_frame(1); mixer_frame(1); break;
        case W_CALLS: w4_calls(); break;
        case W_HBLIRQ: mixer_frame(0); break;   // a scene with a per-line effect: sound + 228 IRQs per frame
        case W_DMA: w5_dma(); break;
        case W_FLASH: w6_save(); break;
        default: w1_logic(); mixer_frame(0); w5_dma(); break;
        }
        DMASAD(1) = (u32)fifo_buf[frame & 1];   // next sound buffer
    }
}
