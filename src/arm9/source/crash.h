// OpenDSi crash handler and watchdog. Clean-room code.
#ifndef ODSI_CRASH_H
#define ODSI_CRASH_H

#include <stdbool.h>
#include <stdint.h>

extern volatile uint32_t crash_main_beat;
extern volatile const char *crash_stage;
extern volatile bool crash_wd_pause;
extern void (*crash_hang_extra)(void);
// ROM of the current/last GBA run (set before the run starts): CRASH.LOG CONTEXT line.
extern char crash_rom[256];
extern volatile const uint32_t *crash_stack_guard;   // 4 painted words at the DTCM stack's low end (NULL: off)
extern volatile bool crash_stack_bad;                // the watchdog tick saw them changed   // more state for a HANG report (the GBA run sets it)  // true during known blocking calls

void crash_init(void);
void crash_stop(void);
void crash_poll(void);          // call once per main-loop frame
void crash_test_arm9(int kind); // 0 = undefined instruction, 1 = data abort
void crash_test_hang(void);
void crash_test_hard_hang(void);
void crash_test_wd7_probe(void);
void crash_test_hang_fs(void);  // hang while the SD is marked busy

#endif
