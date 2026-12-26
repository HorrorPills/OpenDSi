// OpenDSi problem reports (report.c): only if the player said yes. The relay that gets them: relay/worker.js in the repository.
#pragma once
#include <stdbool.h>
#include <stddef.h>
extern int rep_on;                                   // 0: not asked yet, 1: yes, 2: no (volume.cfg)
int rep_cfg(void);                                   // reads it from the card the first time
void rep_set(int on);                                // from now on: earlier problems are never sent
int rep_next(char *out, size_t n, long *end);        // the next problem in CRASH.LOG as text; 0: none. *end: rep_done(*end) when it is sent
void rep_done(long end);
