// The four functions of string.h that the module needs (it has no C library), and strstr/strlen/strcpy.
#include <stddef.h>
#include <stdint.h>
void *memcpy(void *restrict d, const void *restrict s, size_t n)
{
    uint8_t *a = d; const uint8_t *b = s;
    if (!(((uintptr_t)a | (uintptr_t)b) & 3)) for (; n >= 4; n -= 4, a += 4, b += 4) *(uint32_t *)(void *)a = *(const uint32_t *)(const void *)b;
    while (n--) *a++ = *b++;
    return d;
}
void *memmove(void *d, const void *s, size_t n) { uint8_t *a = d; const uint8_t *b = s; if (a <= b) while (n--) *a++ = *b++; else while (n--) a[n] = b[n]; return d; }
void *memset(void *d, int c, size_t n) { uint8_t *a = d; while (n--) *a++ = (uint8_t)c; return d; }
int memcmp(const void *x, const void *y, size_t n) { const uint8_t *a = x, *b = y; for (; n--; a++, b++) if (*a != *b) return *a - *b; return 0; }
size_t strlen(const char *s) { size_t n = 0; while (s[n]) n++; return n; }
char *strcpy(char *restrict d, const char *restrict s) { char *r = d; while ((*d++ = *s++)) {} return r; }
char *strstr(const char *a, const char *b) { size_t n = strlen(b); for (; *a; a++) if (!memcmp(a, b, n)) return (char *)(uintptr_t)a; return NULL; }
