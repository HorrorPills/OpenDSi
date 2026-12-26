// Test of the updater module on a computer: test_host latest | get VERSION OUT | verify FILE.upd | report URL TEXT
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <netdb.h>
#include <sys/socket.h>
#include <time.h>
#include "upd.h"
int upd_main(upd_api_t *a, int op); void (*const volatile rest_fn)(void) = 0;
static FILE *f; static size_t tot;
static int dial(const char *h) { struct addrinfo *r, q = { .ai_family = AF_INET, .ai_socktype = SOCK_STREAM }; if (getaddrinfo(h, "443", &q, &r)) return -1; int s = socket(AF_INET, SOCK_STREAM, 0); printf("dial %s\n", h); return connect(s, r->ai_addr, r->ai_addrlen) ? -1 : s; }
static int snd(int s, const void *p, int n) { return (int)send(s, p, (size_t)n, 0); }
static int rcv(int s, void *p, int n) { return (int)recv(s, p, n > 1400 ? 1400 : (size_t)n, 0); }
static void hang(int s) { close(s); }
static int sink(const void *p, uint32_t n) { tot += n; return fwrite(p, 1, n, f) == n; }
static int back(void *p, uint32_t n) { return (int)fread(p, 1, n, f); }
int main(int c, char **v)
{
    static upd_api_t a; a = (upd_api_t){ .dial = dial, .send = snd, .recv = rcv, .hang = hang, .sink = sink, .back = back, .mem = malloc(UPD_MEM), .repo = "/HorrorPills/OpenDSi" }; a.seed[0] = (uint32_t)time(NULL); a.seed[1] = (uint32_t)getpid();
    int r = -1; (void)c; clock_t t = clock();
    if (!strcmp(v[1], "latest")) r = upd_main(&a, UPD_LATEST);
    if (!strcmp(v[1], "get")) { f = fopen(v[3], "wb"); strcpy(a.ver, v[2]); r = upd_main(&a, UPD_LOAD); fclose(f); }
    if (!strcmp(v[1], "verify")) { f = fopen(v[2], "rb"); fseek(f, 0, SEEK_END); a.size = (uint32_t)ftell(f) - UPD_HEAD; rewind(f); if (fread(a.head, 1, UPD_HEAD, f) != UPD_HEAD) return 9; r = upd_main(&a, UPD_VERIFY); }
    if (!strcmp(v[1], "report")) { a.url = v[2]; a.text = v[3]; r = upd_main(&a, UPD_REPORT); }
    printf("%s: result=%d http=%d tls=%d ver=%s size=%u got=%zu cpu=%.0f ms\n", v[1], r, a.status, a.tls, a.ver, a.size, tot, (double)(clock() - t) * 1000 / CLOCKS_PER_SEC); return r;
}
