// OpenDSi updater module (upd.h). Clean-room code. HTTP/1.1: RFC 9110, 9112.
#include <string.h>
#include "bearssl.h"
#include "upd.h"
#include "pubkey.h"
#define HB 4096
typedef struct {
    br_ssl_client_context sc; br_x509_decoder_context dc;
    struct { const br_x509_class *vt; int n; } x;
    br_sha256_context sha;
    char host[128], loc[2048], line[HB];
    unsigned char in[BR_SSL_BUFSIZE_INPUT], out[1024 + 85];
} mem_t;
#define M ((mem_t *)a->mem)
_Static_assert(sizeof(mem_t) <= UPD_MEM, "UPD_MEM");

// The certificates: only the key of the first one is read (see upd.h).
static mem_t *xm(const br_x509_class **c) { return (mem_t *)(void *)((char *)(uintptr_t)c - offsetof(mem_t, x)); }
static void x_chain(const br_x509_class **c, const char *n) { (void)n; xm(c)->x.n = 0; }
static void x_cert(const br_x509_class **c, uint32_t n) { (void)n; if (!xm(c)->x.n) br_x509_decoder_init(&xm(c)->dc, 0, 0); }
static void x_app(const br_x509_class **c, const unsigned char *b, size_t n) { if (!xm(c)->x.n) br_x509_decoder_push(&xm(c)->dc, b, n); }
static void x_endc(const br_x509_class **c) { xm(c)->x.n++; }
static unsigned x_end(const br_x509_class **c) { return br_x509_decoder_get_pkey(&xm(c)->dc) ? 0 : BR_ERR_X509_WRONG_KEY_TYPE; }
static const br_x509_pkey *x_key(const br_x509_class *const *c, unsigned *u) { if (u) *u = BR_KEYTYPE_KEYX | BR_KEYTYPE_SIGN; return br_x509_decoder_get_pkey(&xm((const br_x509_class **)(uintptr_t)c)->dc); }
static const br_x509_class xvt = { sizeof(br_x509_class *), x_chain, x_cert, x_app, x_endc, x_end, x_key };

// A server with an EC key (the relay): the certificate is not checked (upd.h), so a check of its signature would prove nothing.
static uint32_t ec_any(const br_ec_impl *i, const void *h, size_t hn, const br_ec_public_key *k, const void *s, size_t sn) { (void)i; (void)h; (void)hn; (void)k; (void)s; (void)sn; return 1; }

br_prng_seeder br_prng_seeder_system(const char **name) { if (name) *name = "none"; return 0; }      // the seed comes from the program
static int tls_open(upd_api_t *a)
{
    mem_t *m = M; br_ssl_client_context *sc = &m->sc; br_ssl_engine_context *e = &sc->eng;
    static const uint16_t suite[] = { BR_TLS_ECDHE_RSA_WITH_CHACHA20_POLY1305_SHA256, BR_TLS_ECDHE_ECDSA_WITH_CHACHA20_POLY1305_SHA256 };
    br_ssl_client_zero(sc);
    br_ssl_engine_set_versions(e, BR_TLS12, BR_TLS12);
    br_ssl_engine_set_suites(e, suite + !!a->text, 1);                 // GitHub: RSA (it refuses a client that also offers EC keys), the relay: EC
    br_ssl_engine_set_hash(e, br_sha256_ID, &br_sha256_vtable);
    br_ssl_engine_set_prf_sha256(e, &br_tls12_sha256_prf);
    br_ssl_engine_set_ec(e, &br_ec_c25519_m31);
    br_ssl_engine_set_rsavrfy(e, &br_rsa_i31_pkcs1_vrfy);
    br_ssl_client_set_rsapub(sc, &br_rsa_i31_public);
    br_ssl_engine_set_ecdsa(e, &ec_any);
    br_ssl_engine_set_chacha20(e, &br_chacha20_ct_run);
    br_ssl_engine_set_poly1305(e, &br_poly1305_ctmul_run);
    br_ssl_engine_set_chapol(e, &br_sslrec_in_chapol_vtable, &br_sslrec_out_chapol_vtable);
    m->x.vt = &xvt; br_ssl_engine_set_x509(e, &m->x.vt);
    br_ssl_engine_set_buffers_bidi(e, m->in, sizeof m->in, m->out, sizeof m->out);
    br_ssl_engine_inject_entropy(e, a->seed, sizeof a->seed); a->seed[0]++;
    return br_ssl_client_reset(sc, m->host, 0);
}
// Runs the engine until the program can send (want = SENDAPP) or has data (RECVAPP). 0: the connection has ended.
static unsigned tls_run(upd_api_t *a, int s, unsigned want)
{
    br_ssl_engine_context *e = &M->sc.eng;
    for (;;) {
        unsigned st = br_ssl_engine_current_state(e); size_t n; unsigned char *b; int k;
        if (st & BR_SSL_CLOSED) { a->tls = br_ssl_engine_last_error(e); return 0; }
        if (st & BR_SSL_SENDREC) { b = br_ssl_engine_sendrec_buf(e, &n); k = a->send(s, b, (int)n); if (k <= 0) return 0; br_ssl_engine_sendrec_ack(e, (size_t)k); continue; }
        if (st & want) return st;
        if (st & BR_SSL_RECVREC) { b = br_ssl_engine_recvrec_buf(e, &n); k = a->recv(s, b, (int)n); if (k <= 0) return 0; br_ssl_engine_recvrec_ack(e, (size_t)k); continue; }
        return 0;
    }
}
static int tls_byte(upd_api_t *a, int s)
{
    size_t n; unsigned char *b, c;
    if (!tls_run(a, s, BR_SSL_RECVAPP)) return -1;
    b = br_ssl_engine_recvapp_buf(&M->sc.eng, &n); c = *b; br_ssl_engine_recvapp_ack(&M->sc.eng, 1);
    return c;
}
static char *add(char *d, char *e, const char *s) { while (*s && d < e) *d++ = *s++; *d = 0; return d; }
static int same(const char *l, const char *n)                   // a header name, any case
{
    while (*n) { char c = *l++; if (c >= 'A' && c <= 'Z') c += 32; if (c != *n++) return 0; }
    return 1;
}
// One request. loc: "https://host/path". Returns the connection with the body to come (status 200), -1 after a redirect (loc: the new address), -2: an error.
static int request(upd_api_t *a, const char *how, uint32_t *len, int *err)
{
    mem_t *m = M; int s, k = 0; size_t n; const char *p = m->loc + 8, *body = a->text; char *q = m->line, *e = m->line + HB - 1; unsigned char *b;
    *err = UE_HTTP; a->status = 0; a->tls = 0;
    if (memcmp(m->loc, "https://", 8)) return -2;
    while (*p && *p != '/' && k < 127) m->host[k++] = *p++;
    m->host[k] = 0;
    q = add(q, e, how); q = add(q, e, *p ? p : "/"); q = add(q, e, " HTTP/1.1\r\nHost: "); q = add(q, e, m->host);
    q = add(q, e, "\r\nUser-Agent: OpenDSi\r\nAccept: */*\r\nConnection: close\r\n");
    if (body) {
        char d[12]; int i = 11; uint32_t v = (uint32_t)strlen(body);
        d[i] = 0;
        do d[--i] = (char)('0' + v % 10); while (v /= 10);
        q = add(add(add(q, e, "Content-Type: text/plain\r\nContent-Length: "), e, d + i), e, "\r\n");
    }
    q = add(q, e, "\r\n"); if (body) q = add(q, e, body);
    *err = UE_NET; s = a->dial(m->host);
    if (s < 0) return -2;
    *err = UE_TLS;
    if (!tls_open(a)) goto bad;
    for (p = m->line; p < q;) {
        if (!tls_run(a, s, BR_SSL_SENDAPP)) goto bad;
        b = br_ssl_engine_sendapp_buf(&m->sc.eng, &n);
        if (n > (size_t)(q - p)) n = (size_t)(q - p);
        memcpy(b, p, n); br_ssl_engine_sendapp_ack(&m->sc.eng, n); p += n;
    }
    br_ssl_engine_flush(&m->sc.eng, 0);
    *len = 0;
    for (int ln = 0;; ln++) {                                   // the header lines
        int c, i = 0;
        while ((c = tls_byte(a, s)) != '\n') { if (c < 0) goto bad; if (c != '\r' && i < HB - 1) m->line[i++] = (char)c; }
        m->line[i] = 0;
        if (!i) break;
        char *v = m->line;
        if (!ln) { while (*v && *v != ' ') v++; while (*v == ' ') v++; while (*v >= '0' && *v <= '9') a->status = a->status * 10 + *v++ - '0'; continue; }
        while (*v && *v != ':') v++;
        if (*v) v++;
        while (*v == ' ') v++;
        if (same(m->line, "location:")) add(m->loc, m->loc + sizeof m->loc - 1, v);
        if (same(m->line, "content-length:")) while (*v >= '0' && *v <= '9') *len = *len * 10 + (uint32_t)(*v++ - '0');
    }
    if (a->status == 200) return s;
    *err = UE_HTTP; a->hang(s);
    return a->status >= 301 && a->status <= 308 ? -1 : -2;
bad:
    a->hang(s); return -2;
}
static int latest(upd_api_t *a)                                 // github.com sends the address of the newest release: .../releases/tag/0.5.1
{
    mem_t *m = M; char *e = m->loc + sizeof m->loc - 1; uint32_t len; int err;
    add(add(add(m->loc, e, "https://github.com"), e, a->repo), e, "/releases/latest");
    int s = request(a, "HEAD ", &len, &err);
    if (s >= 0) a->hang(s);
    if (s != -1) return s >= 0 ? UE_HTTP : err;
    const char *t = strstr(m->loc, "/releases/tag/");
    if (!t || strlen(t + 14) >= sizeof a->ver) return UE_HTTP;
    strcpy(a->ver, t + 14);
    return UE_OK;
}
static uint32_t le32(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static int load(upd_api_t *a)                                   // the file OpenDSi.upd of release a->ver
{
    mem_t *m = M; char *e = m->loc + sizeof m->loc - 1; uint32_t len = 0, got = 0; int err, s = -1; size_t n;
    char *q = add(add(add(m->loc, e, "https://github.com"), e, a->repo), e, "/releases/download/");
    add(add(q, e, a->ver), e, "/OpenDSi.upd");
    for (int k = 0; k < 5 && s == -1; k++) s = request(a, "GET ", &len, &err);
    if (s < 0) return s == -1 ? UE_HTTP : err;
    err = len <= UPD_HEAD || len > 16u << 20 ? UE_FILE : UE_OK;
    a->size = len - UPD_HEAD;
    while (!err && got < len) {
        if (!tls_run(a, s, BR_SSL_RECVAPP)) { err = UE_NET; break; }
        unsigned char *b = br_ssl_engine_recvapp_buf(&m->sc.eng, &n);
        if (n > len - got) n = len - got;
        if (got < UPD_HEAD) {
            if (n > UPD_HEAD - got) n = UPD_HEAD - got;
            memcpy(a->head + got, b, n);
            if (got + n == UPD_HEAD && (memcmp(a->head, "ODSIUPD1", 8) || le32(a->head + 280) != a->size)) err = UE_FILE;
        } else if (!a->sink(b, (uint32_t)n)) err = UE_CARD;
        br_ssl_engine_recvapp_ack(&m->sc.eng, n); got += (uint32_t)n;
    }
    a->hang(s);
    return err;
}
static int verify(upd_api_t *a)                                 // the signature, over what is on the card now
{
    mem_t *m = M; unsigned char h[32], x[32]; uint32_t left = le32(a->head + 280);
    static const unsigned char oid[] = { 9, 0x60, 0x86, 0x48, 1, 0x65, 3, 4, 2, 1 };      // SHA-256
    br_rsa_public_key k = { (unsigned char *)(uintptr_t)upd_n, sizeof upd_n, (unsigned char *)(uintptr_t)upd_e, sizeof upd_e };
    if (memcmp(a->head, "ODSIUPD1", 8) || left != a->size) return UE_FILE;
    br_sha256_init(&m->sha); br_sha256_update(&m->sha, a->head + 264, 20);
    while (left) {
        int n = a->back(m->in, left < 16384 ? left : 16384);
        if (n <= 0) return UE_CARD;
        br_sha256_update(&m->sha, m->in, (size_t)n); left -= (uint32_t)n;
    }
    br_sha256_out(&m->sha, h);
    if (!br_rsa_i31_pkcs1_vrfy(a->head + 8, 256, oid, 32, &k, x) || memcmp(h, x, 32)) return UE_SIGN;
    memcpy(a->ver, a->head + 264, 16); a->ver[15] = 0;
    return UE_OK;
}
// The key calculation of TLS takes 0.2 s: it gives the processor back between its steps (build.sh puts the call in), or the menu would stop.
extern void (*const volatile rest_fn)(void);                    // word 1 of the module, set by update.c
void upd_rest(int i); void upd_rest(int i) { if (!(i & 1) && rest_fn) rest_fn(); }
#ifndef UPD_HOST
void mm_real(uint32_t *d, const uint32_t *x, const uint32_t *y, const uint32_t *m, uint32_t m0i);
void br_i31_montymul(uint32_t *d, const uint32_t *x, const uint32_t *y, const uint32_t *m, uint32_t m0i) { upd_rest(0); mm_real(d, x, y, m, m0i); }   // RSA: 60 times 3 ms
#endif
static int report(upd_api_t *a)
{
    uint32_t len; int err;
    strcpy(M->loc, a->url);
    int s = request(a, "POST ", &len, &err);
    if (s >= 0) a->hang(s);
    return s >= 0 ? UE_OK : s == -1 ? UE_HTTP : err;
}
int upd_main(upd_api_t *a, int op) { return op == UPD_REPORT ? report(a) : op == UPD_LATEST ? latest(a) : op == UPD_LOAD ? load(a) : verify(a); }
