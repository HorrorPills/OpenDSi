// OpenDSi .nds loader. Clean-room code.
#ifndef ODSI_NDS_LOADER_H
#define ODSI_NDS_LOADER_H

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    char stage[24];
    char reason[64];
    char gamecode[5];
    uint8_t unitcode;
    bool retail;
    uint32_t bytes;
    uint32_t stage_ms;
    uint32_t total_ms;
} nds_result_t;

// Boots the file. Returns only on failure (or after a dry run).
bool nds_boot(const char *path, bool dry_run, nds_result_t *r);
bool nds_heap_blocks_stage(void);   // true after a GBA run: restart first (main.c launch.txt)

// Writes a PREV_SESSION line if the last launch did not return.
void nds_check_last_session(void);

#endif
