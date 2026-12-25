// OpenDSi Wi-Fi debug link. Clean-room code.
#ifndef ODSI_NET_H
#define ODSI_NET_H

#include <stdbool.h>

typedef void (*net_run_cb_t)(const char *path);

void net_start(net_run_cb_t run_cb);
void net_poll(void);
void net_close(void);
void net_shutdown(void);
void net_pause(void);     // radio off while a game runs
void net_resume(void);    // radio on, join again
bool net_linked(void);
bool net_online(void);
bool net_settled(void);
bool net_failed_or_waiting(void);
void net_set_quiet(bool on);     // true: start no Wi-Fi join (SD-heavy work)  // retry wait, failed or off  // no Wi-Fi scan or join in progress
const char *net_status(void);
// UI: status corner and the Wi-Fi screen
bool net_dev(void);              // a development console (host.cfg)
int net_ui_state(void);          // 0 off, 1 not connected, 2 connected
const char *net_ui_text(void);
const char *net_ui_ssid(void);
bool net_joining(void);
void net_user_idle(void);
bool net_scan_open(void);
int net_scan_n(void);
void net_scan_sort(void);
void net_scan_get(int i, char *ssid, bool *locked);
void net_join(int i, const char *pass);
bool net_join_failed(void);
void net_radio_note(const char *why);   // log: the counters of the Wi-Fi driver
bool net_serve(bool on);                // upload mode: join the network, no link to a computer
void net_ip(char *s);
bool net_off_or_failed(void);
int net_scan_new(void);                 // test: networks of the scan that runs now
void net_test_cfg(char *ssid, char *pass);
void net_scan_close(bool on, bool save);

#endif
