// PSG mapping check (Mac): unit values, then the notes a game plays.
// Build and run: ./run.sh [rom.gba frames]
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "gba.h"
#include "psg.h"

static int bad;
#define CHECK(what, got, want) do { if ((long)(got) != (long)(want)) { printf("FAIL %s: %ld, want %ld\n", what, (long)(got), (long)(want)); bad++; } } while (0)

static void put16(uint8_t *io, int o, int v) { io[o] = v & 0xFF; io[o + 1] = v >> 8; }

static void unit(void)
{
    uint8_t io[0x400] = { 0 }, trig[4] = { 0 };
    psg_t s; psg_out_t o[4];
    psg_reset(&s, trig);
    put16(io, 0x84, 0x80);
    put16(io, 0x80, 0xFF77);                       // all channels both sides, master 7/7
    put16(io, 0x82, 2);                            // 100 %
    put16(io, 0x62, 0xF000 | 2 << 6); put16(io, 0x64, 1750);      // 50 % duty, 439.8 Hz
    put16(io, 0x68, 0x8000); put16(io, 0x6C, 1750);               // volume 8
    io[0x70] = 0x80; put16(io, 0x72, 0x2000); put16(io, 0x74, 1750);
    put16(io, 0x78, 0xF000); put16(io, 0x7C, 1 | 3 << 4);         // r=1, s=3: 32768 Hz
    for (int c = 0; c < 4; c++) trig[c] = 1;
    psg_frame(&s, io, trig, o);
    CHECK("ch1 on", o[0].on, 1); CHECK("ch1 restart", o[0].restart, 1);
    CHECK("ch1 period", o[0].period, 4762); CHECK("ch1 duty", o[0].duty, 3);
    CHECK("ch1 vol", o[0].vol, 32); CHECK("ch1 pan", o[0].pan, 64);
    CHECK("ch2 vol", o[1].vol, 17);                // 8/15 of 32
    CHECK("ch3 period", o[2].period, 2381); CHECK("ch3 vol", o[2].vol, 32);
    CHECK("ch4 period", o[3].period, 511); CHECK("ch4 on", o[3].on, 1);
    put16(io, 0x80, 0x1E77);                       // channel 1 left only
    psg_frame(&s, io, trig, o);
    CHECK("left pan", o[0].pan, 0); CHECK("left vol", o[0].vol, 16); CHECK("no restart", o[0].restart, 0);
    put16(io, 0x82, 0);                            // 25 %
    psg_frame(&s, io, trig, o);
    CHECK("25% vol", o[0].vol, 4);
    // Envelope: decrease every 1/64 s from 15: silent after 15 steps (14 frames).
    put16(io, 0x82, 2); put16(io, 0x80, 0xFF77);
    put16(io, 0x62, 0xF100); trig[0]++;
    int f = 0; do { psg_frame(&s, io, trig, o); f++; } while (o[0].on && f < 100);
    CHECK("envelope frames", f, 14);
    // Length 64/256 s with the length flag: off after 15 frames.
    put16(io, 0x68, 0x8000); put16(io, 0x6C, 0x4000 | 1750); trig[1]++;
    f = 0; do { psg_frame(&s, io, trig, o); f++; } while (o[1].on && f < 100);
    CHECK("length frames", f, 15);
    // Sweep up (time 1, shift 2) from 1000: 1250, 1562, 1952, then overflow: off.
    put16(io, 0x60, 0x12); put16(io, 0x62, 0xF000); put16(io, 0x64, 1000); trig[0]++;
    psg_frame(&s, io, trig, o);
    CHECK("sweep moved", o[0].period < (uint16_t)(((uint64_t)1048 * 16756991u) >> 20), 1);
    for (f = 0; o[0].on && f < 10; f++) psg_frame(&s, io, trig, o);
    CHECK("sweep overflow off", o[0].on, 0);
    // Master off silences everything.
    put16(io, 0x84, 0); psg_frame(&s, io, trig, o);
    CHECK("master off", o[0].on + o[1].on + o[2].on + o[3].on, 0);
    int8_t n7[PSG_NOISE7_LEN], w[32]; psg_noise(n7, PSG_NOISE7_LEN, true);
    CHECK("noise7 periodic", memcmp(n7, n7 + 127, 127), 0);
    uint8_t wr[16] = { 0xF0 }; psg_wave(w, wr); CHECK("wave hi", w[0], 112); CHECK("wave lo", w[1], -128);
    printf("unit: %s\n", bad ? "FAILED" : "ok");
}

static psg_t st; static unsigned cnt[4], frames_on[4];
static void on_frame(void *ctx, u32 frame)
{
    gba_t *g = ctx; psg_out_t o[4];
    psg_frame(&st, g->io, g->psg_trig, o);
    for (int c = 0; c < 4; c++) {
        frames_on[c] += o[c].on;
        if (o[c].restart && o[c].on && cnt[c]++ < 4)
            printf("frame %u ch%d %.1f Hz vol %u pan %u duty %u\n", frame, c + 1,
                   16756991.0 / o[c].period / (c < 2 ? 8 : c == 2 ? 32 : 1), o[c].vol, o[c].pan, o[c].duty);
    }
}

int main(int argc, char **argv)
{
    unit();
    if (argc < 3) return bad;
    FILE *f = fopen(argv[1], "rb"); if (!f) return 2;
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    static gba_t g; g.rom = malloc(n); if (fread(g.rom, 1, n, f) != (size_t)n) return 2; fclose(f); g.rom_size = (u32)n;
    gba_mem_alloc(&g); memset(g.sram, 0xFF, GBA_SRAM_SIZE); g.save_type = GBA_SAVE_FLASH128;
    gba_reset(&g);
    psg_reset(&st, g.psg_trig);
    g.on_frame = on_frame; g.ctx = &g;
    gba_run(&g, (u32)atoi(argv[2]), 4000000000ull);
    for (int c = 0; c < 4; c++) printf("ch%d: %u note starts, audible %u frames\n", c + 1, cnt[c], frames_on[c]);
    return bad;
}
