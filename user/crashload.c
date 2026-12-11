/* The crash tester's victim. tools/crashtest.py runs it, cuts the power, and runs it again.
 *
 *   crashload send SEED BATCH   append numbered records for ever; print ACK n after each
 *                               commit, which promises that records 1..n are safe
 *   crashload check SEED        read the log back and say how many records it holds
 *
 * Record n's contents follow from SEED and n alone, so what should be there is known. */
#include "ulib.h"

static uint64_t mix(uint64_t x)
{
    x ^= x >> 30; x *= 0xbf58476d1ce4e5b9UL; x ^= x >> 27; x *= 0x94d049bb133111ebUL;
    return x ^ x >> 31;
}
static size_t make(uint64_t *w, uint64_t seed, uint64_t n)
{
    size_t words = 2 + mix(seed ^ n * 0x9e3779b97f4a7c15UL) % 60;
    w[0] = n;
    for (size_t i = 1; i < words; i++) w[i] = mix(seed + n * 1000 + i);
    return words * 8;
}

int main(int argc, char **argv)
{
    static uint64_t w[64], got[ZJ_REC_MAX / 8];
    if (argc < 3) die("usage: crashload send|check SEED [BATCH]\n");
    uint64_t seed = (uint64_t)atoi(argv[2]), n = 0, cursor = 0;
    struct zj_olog_rec r;
    int e;
    while ((e = olog_read(&cursor, &r, got, sizeof got)) == 1) {
        size_t len = make(w, seed, ++n);
        if (r.len != len || memcmp(w, got, len)) die("CHECK BAD record %lu is not what was sent\n", n);
    }
    if (e < 0) die("CHECK BAD read error %d after record %lu\n", e, n);
    printf("CHECK OK %lu\n", n);
    if (strcmp(argv[1], "send")) return 0;
    int batch = argc > 3 ? (int)atoi(argv[3]) : 16;
    for (;;) {
        for (int i = 0; i < batch; i++) {
            size_t len = make(w, seed, ++n);
            if (olog_append(1, w, len)) { printf("LOG FULL\n"); return 0; }
        }
        if (olog_commit()) die("crashload: commit failed\n");
        printf("ACK %lu\n", n);
    }
}
