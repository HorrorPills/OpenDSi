// OpenDSi: GBA picture on the DS 2D engine (top screen). Clean-room code.
#ifndef ODSI_GBA_VIDEO_H
#define ODSI_GBA_VIDEO_H

#include "../../gbacore/gba.h"

void gbav_start(gba_t *g);       // VRAM banks A/B/D for the game, all VRAM dirty
void gbav_present(gba_t *g);     // once per GBA frame: copy + register translation
extern volatile u32 gbav_vblanks;   // DS VBlank count (frame pacing)
void gbav_stop(void);            // after the game: border IRQ off, brightness normal

#ifdef ODSI_DEV
bool gbav_shot(const char *path);   // top screen -> 24-bit BMP
#endif

#endif
