// OpenDSi upload mode: a small web server for one page that adds and manages games on the SD card (upload.c), its screen: ui_upload.h.
#pragma once
#include <stdbool.h>
#include <stdint.h>

typedef struct {
    char name[100];             // the file that arrives now or arrived last
    uint32_t size, done, kbs;   // bytes, KB/s
    bool busy, last, out;       // a file arrives or (out) leaves; it is complete and gets its name
    bool changed;               // files came, went or have new names
    int files, seen;            // files added; pages opened
} up_state_t;
extern up_state_t up;

// ip: only requests to this address are served. tick: called at least every 30 ms while a file arrives; false: stop that file.
bool up_open(const char *ip, int port, bool (*tick)(void));
void up_poll(void);             // one round, never waits (but a file is received to its end)
void up_close(void);
int up_delete(const char *path, bool save);  // a game or save goes, save: also the save of this game. 0: good, 1: the file stays, 2: only its save stays
bool up_has_save(const char *game);
void up_moved(const char *from, const char *to);   // ui_upload.h: a file has a new name or (to: NULL) is gone: favorites and recent games follow
extern const unsigned char up_page[];   // upload_page.c: the page, gzip
extern const unsigned int up_page_n;
