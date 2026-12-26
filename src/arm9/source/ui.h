// OpenDSi UI (ui.c): home screen, game browser, settings.
#pragma once
#include <stdbool.h>

enum { UI_NDS = 0, UI_GBA = 1, UI_SD = 2, UI_SETTINGS = 3, UI_TOOLS = 4, UI_POLL = 5, UI_RUN = 6, UI_BACK = 7, UI_UPLOAD = 8 };

// Called each frame; true: the UI returns UI_POLL (the caller has work, e.g. a remote run).
extern bool (*ui_poll_hook)(void);

// Home (intro: the boot animation and jingle first). Returns UI_NDS / GBA / SD / SETTINGS / UPLOAD / TOOLS / POLL.
int ui_home(bool intro);
// Browser for UI_NDS / UI_GBA / UI_SD. UI_RUN: out holds the path. Also UI_BACK, UI_SETTINGS, UI_POLL.
int ui_browse(int what, char *out, int out_n);
// A game started: the recent list (3).
void ui_note_played(const char *path);

typedef struct { const char *label; int *val; int min, max, step; const char *suffix; void (*apply)(int v); } ui_setting_t;
// Upload mode: a web page on the DSi that puts games on the card. test_s: a test, back after so many seconds (0: the button).
int ui_upload(int test_s);
// Settings rows. Returns UI_BACK or UI_POLL.
int ui_settings(ui_setting_t *it, int n);
// The caller restores its own video mode after any of these.
// Before a game or the text console: the pictures of the UI give their memory back.
void ui_self(int argc, char **argv);    // remember the path of this program
void ui_restart_block(unsigned short *b);    // the 1 KB for it
void ui_restart_self(void);             // before a restart: Unlaunch starts this program again
bool ui_dark_now(void);
extern int ui_dark;                     // Dark mode: 0 off, 1 on, 2 at night
void ui_close(void);
void ui_loading(void);                  // a game starts: loading screen; then ui_close
void ui_error(const char *title, const char *text, const char *cause);   // OK button
void ui_test(int n);
