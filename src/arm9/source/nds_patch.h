// OpenDSi: DS card games from the SD card: finds and replaces the card functions of a game. Clean-room code.
#ifndef NDS_PATCH_H
#define NDS_PATCH_H
#include <stdint.h>
#include <stdbool.h>
enum { NP_PIO = 1, NP_DMA = 2, NP_ID9 = 4, NP_RAW = 8, NP_ID7 = 16, NP_MEM = 32, NP_SPI = 64, NP_NOROOM = 128, NP_IDLE = 256, NP_END = 512, NP_LOCK = 1024, NP_CIRQ = 2048, NP_REG1 = 4096, NP_FULL = 8192 };
typedef struct {
    uint8_t *a9, *a7;              // the binaries (ARM9: unpacked), word aligned
    uint32_t a9_len, a7_len, a9_ram, a7_ram, chip_id;
    const uint32_t *eng9; uint32_t eng9_words;
    const uint32_t *raw9; uint32_t raw9_words;
    uint32_t eng9_ram;             // address of the ARM9 engine (+8: before a DMA read)
    uint32_t eng7;                 // address of the ARM7 engine (+0 idle, +4 save chip)
    uint32_t found;                // NP_ bits
    uint32_t pio_at, dma_at;       // addresses, for the log
} ndspatch_t;
void nds_patch(ndspatch_t *p);
// Module parameters (SDK magic). NULL: none.
uint32_t *nds_modparams(uint8_t *a9, uint32_t len);
// Unpacks an ARM9 module in place (buf has room for *len + extra). Returns false when the data is wrong.
bool nds_unpack9(uint8_t *buf, uint32_t *len, uint32_t room, uint32_t ram);
#endif
