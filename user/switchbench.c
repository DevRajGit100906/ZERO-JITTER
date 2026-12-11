/* The cost of a context switch: two processes on one hart do nothing but yield to each
 * other, and one of them times the round trip from yield to resume (two switches). */
#include "ulib.h"

int main(void)
{
    enum { N = 20000 };
    static uint32_t lat[N];
    memset(lat, 0, sizeof lat);
    affinity(1);
    uint64_t t = rdcycle();
    for (int i = 0; i < 1000; i++) getpid();
    const uint64_t sys = (rdcycle() - t) / 1000;
    int other = fork();
    if (other == 0) for (;;) yield();
    for (int i = 0; i < 100; i++) yield();
    for (int i = 0; i < N; i++) { t = rdcycle(); yield(); lat[i] = (uint32_t)(rdcycle() - t); }
    kill(other);
    wait(0);
    sort_u32(lat, N);
    printf("null system call: %lu cycles\n", sys);
    printf("SWITCH yield to resume, two switches: p50 %u p99 %u max %u cycles\n", lat[N / 2], lat[N * 99 / 100], lat[N - 1]);
    return 0;
}
