// OpenDSi: GBA Direct Sound -> DS sound channels. Clean-room code.
#ifndef ODSI_GBA_AUDIO_H
#define ODSI_GBA_AUDIO_H

#include "../../gbacore/gba.h"

void gbaa_prealloc(void);                   // ring + PSG buffers (before the ROM cache)
void gbaa_begin(gba_t *g);                  // before the run: hook the core
void gbaa_sample(void *ctx, int ch, s8 v);  // core callback: one played byte
void gbaa_frame(void);                      // once per GBA frame
void gbaa_end(void);                        // after the run: channels off
bool gbaa_wants_more(void);                 // buffer below target: run the next frame without waiting

#endif
