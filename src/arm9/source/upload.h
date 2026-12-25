// OpenDSi upload mode: a small web server for one page that puts games on the SD card (upload.c), its screen: ui_upload.h.
#pragma once
#include <stdbool.h>
#include <stdint.h>

typedef struct {
    char name[100];             // the file that arrives now or arrived last
    uint32_t size, done, kbs;   // bytes, KB/s
    bool busy, last;            // a file arrives; it is complete and gets its name
    int files, seen;            // files added; pages opened
} up_state_t;
extern up_state_t up;

// ip: only requests to this address are served. tick: called at least every 30 ms while a file arrives; false: stop that file.
bool up_open(const char *ip, int port, bool (*tick)(void));
void up_poll(void);             // one round, never waits (but a file is received to its end)
void up_close(void);
extern const unsigned char up_page[];   // upload_page.c: the page, gzip
extern const unsigned int up_page_n;
