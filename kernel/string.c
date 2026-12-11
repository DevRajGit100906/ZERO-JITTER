#include "kernel.h"

void *memset(void *d, int c, size_t n)
{
    u8 *p = d;
    u64 w = (u8)c * 0x0101010101010101UL;
    while (n && ((u64)p & 7)) { *p++ = (u8)c; n--; }
    for (; n >= 8; n -= 8, p += 8) *(u64 *)p = w;
    while (n--) *p++ = (u8)c;
    return d;
}

void *memcpy(void *d, const void *s, size_t n)
{
    u8 *p = d; const u8 *q = s;
    if ((((u64)p | (u64)q) & 7) == 0)
        for (; n >= 8; n -= 8, p += 8, q += 8) *(u64 *)p = *(const u64 *)q;
    while (n--) *p++ = *q++;
    return d;
}

void *memmove(void *d, const void *s, size_t n)
{
    u8 *p = d; const u8 *q = s;
    if (p <= q || p >= q + n) return memcpy(d, s, n);
    while (n--) p[n] = q[n];
    return d;
}

int memcmp(const void *a, const void *b, size_t n)
{
    const u8 *p = a, *q = b;
    for (; n--; p++, q++) if (*p != *q) return *p - *q;
    return 0;
}

size_t strlen(const char *s) { size_t n = 0; while (s[n]) n++; return n; }
int strcmp(const char *a, const char *b) { while (*a && *a == *b) a++, b++; return (u8)*a - (u8)*b; }
int strncmp(const char *a, const char *b, size_t n)
{
    while (n && *a && *a == *b) a++, b++, n--;
    return n ? (u8)*a - (u8)*b : 0;
}
char *strlcpy(char *d, const char *s, size_t n)
{
    size_t i = 0;
    if (n) { for (; i + 1 < n && s[i]; i++) d[i] = s[i]; d[i] = 0; }
    return d;
}

u64 strtou(const char *s, const char **end)
{
    u64 v = 0; int base = 10;
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) base = 16, s += 2;
    for (;; s++) {
        int d = *s >= '0' && *s <= '9' ? *s - '0' : *s >= 'a' && *s <= 'f' ? *s - 'a' + 10 : 99;
        if (d >= base) break;
        v = v * base + d;
    }
    if (end) *end = s;
    return v;
}

/* CRC32C (Castagnoli), eight bytes at a time: t[k][b] is the effect of byte b followed
 * by k zero bytes, so eight lookups replace eight dependent steps. crc32c_init runs
 * once, on the boot hart, before anyone needs it. */
static u32 t[8][256];
void crc32c_init(void)
{
    for (u32 i = 0; i < 256; i++) {
        u32 c = i;
        for (int k = 0; k < 8; k++) c = c & 1 ? (c >> 1) ^ 0x82F63B78 : c >> 1;
        t[0][i] = c;
    }
    for (u32 i = 0; i < 256; i++)
        for (int k = 1; k < 8; k++) t[k][i] = t[0][t[k - 1][i] & 0xff] ^ (t[k - 1][i] >> 8);
}
u32 crc32c(u32 crc, const void *buf, size_t n)
{
    const u8 *p = buf;
    crc = ~crc;
    while (n && ((u64)p & 7)) { crc = t[0][(crc ^ *p++) & 0xff] ^ (crc >> 8); n--; }
    for (; n >= 8; n -= 8, p += 8) {
        u64 v = *(const u64 *)p ^ crc;
        crc = t[7][v & 0xff] ^ t[6][v >> 8 & 0xff] ^ t[5][v >> 16 & 0xff] ^ t[4][v >> 24 & 0xff] ^
              t[3][v >> 32 & 0xff] ^ t[2][v >> 40 & 0xff] ^ t[1][v >> 48 & 0xff] ^ t[0][v >> 56];
    }
    while (n--) crc = t[0][(crc ^ *p++) & 0xff] ^ (crc >> 8);
    return ~crc;
}

void isort(u64 *a, size_t n)
{
    size_t gap = 1;
    while (gap < n / 3) gap = gap * 3 + 1;
    for (; gap; gap /= 3)
        for (size_t i = gap; i < n; i++) {
            u64 v = a[i]; size_t j = i;
            for (; j >= gap && a[j - gap] > v; j -= gap) a[j] = a[j - gap];
            a[j] = v;
        }
}
