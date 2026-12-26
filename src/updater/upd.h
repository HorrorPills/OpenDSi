// OpenDSi updater module: a small HTTPS client and the check of a release. Clean-room code (TLS: BearSSL, third_party/bearssl).
// The module is not part of the program in memory: it lies in OpenDSi.nds (its file system), update.c loads it for the time of a check.
//
// A release has the file OpenDSi.upd: 8 bytes "ODSIUPD1", 256 bytes signature, 16 bytes version, 4 bytes size, then OpenDSi.nds.
// Signature: RSA 2048, PKCS #1 v1.5, SHA-256, over all that follows it. So the version belongs to the program, and nobody can send an old one.
// The TLS connection does not check the certificate of the server (the clock of a DSi is often wrong, and root certificates change with the
// years): the signature protects the program, and an attacker can only hide an update or offer one that then fails.
// UPD_REPORT sends a problem report to our relay (relay/worker.js in the repository), only if the player said yes (source/report.c).
#pragma once
#include <stdint.h>
#define UPD_MAGIC 0x31445055u            // "UPD1"
#define UPD_MEM   (44 * 1024)
#define UPD_HEAD  284u                   // bytes before the program in OpenDSi.upd
enum { UPD_LATEST = 0, UPD_LOAD = 1, UPD_VERIFY = 2, UPD_REPORT = 3 };
enum { UE_OK = 0, UE_NET = 1, UE_TLS = 2, UE_HTTP = 3, UE_CARD = 4, UE_FILE = 5, UE_SIGN = 6, UE_STOP = 7 };
typedef struct upd_api {
    // From the program. A connection to port 443; send and recv wait, they return the bytes or -1.
    int  (*dial)(const char *host);
    int  (*send)(int s, const void *p, int n);
    int  (*recv)(int s, void *p, int n);
    void (*hang)(int s);
    int  (*sink)(const void *p, uint32_t n);          // LOAD: the next bytes of the program for the card; 0: stop
    int  (*back)(void *p, uint32_t n);                // VERIFY: the next bytes of the program from the card; bytes or -1
    void *mem;                                        // UPD_MEM bytes
    uint32_t seed[8];
    const char *repo;                                 // "/owner/name"
    const char *url, *text;                           // REPORT: "https://host/path" gets this text (POST)
    // Results
    char ver[16];                                     // LATEST: the newest version. LOAD, VERIFY: the version of the file
    uint32_t size;                                    // bytes of the program
    int status, tls;                                  // the last HTTP status, the last error of the TLS part
    uint8_t head[UPD_HEAD];
} upd_api_t;
typedef int (*upd_fn_t)(upd_api_t *a, int op);        // UE_...
