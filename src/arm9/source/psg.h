// OpenDSi: GBA PSG channels 1-4 -> DS sound channel settings. Pure logic, also
// built on the Mac (src/tools/psgtest). Clean-room, from GBATEK "GBA Sound
// Channel 1-4" and "GBA Sound Control Registers".
#ifndef ODSI_PSG_H
#define ODSI_PSG_H

#include <stdbool.h>
#include <stdint.h>

enum { PSG_SQUARE, PSG_WAVE, PSG_NOISE };

typedef struct {
    uint8_t on;          // 0: silent
    uint8_t restart;     // start the channel again
    uint8_t duty;        // square: DS duty (0..5); wave: 64-digit mode; noise: 7-bit
    uint8_t vol, pan;    // DS volume 0..127 (T322: with the divider 4), pan 0..127
    uint16_t period;     // DS timer period (16.756991 MHz ticks per sample)
} psg_out_t;

typedef struct {
    uint8_t seen[4];     // restart counters handled so far
    bool on[4];
    uint8_t vol[4];      // envelope volume (channels 1, 2, 4)
    uint8_t env_t[4];
    uint16_t len[4];     // length counter, 1/256 s
    uint16_t freq1;      // channel 1 frequency under sweep
    uint8_t sweep_t;
    uint32_t cyc;        // GBA cycles not yet given to the 512 Hz sequencer
    uint8_t step;
} psg_t;

void psg_reset(psg_t *s, const uint8_t trig[4]);
// One GBA frame: io = the 0x04000000 register bytes, trig = restart counters.
void psg_frame(psg_t *s, const uint8_t *io, const uint8_t trig[4], psg_out_t out[4]);

// Noise waveforms as signed 8-bit samples (one per LFSR step). 7-bit: 127
// steps repeated 4 times (508 bytes, a whole number of words); 15-bit: the
// first 32764 of its 32767 steps.
#define PSG_NOISE7_LEN  508
#define PSG_NOISE15_LEN 32764
void psg_noise(int8_t *out, int len, bool seven);
// Wave RAM (16 bytes) -> 32 signed 8-bit samples.
void psg_wave(int8_t out[32], const uint8_t *wave_ram);

#endif
