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
bool net_settled(void);
bool net_failed_or_waiting(void);
void net_set_quiet(bool on);     // true: start no Wi-Fi join (SD-heavy work)  // retry wait, failed or off  // no Wi-Fi scan or join in progress
const char *net_status(void);

#endif
