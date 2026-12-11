// user/noise.c's loop, on Linux: how often is a pinned core taken away, and for how long?
//   noise SECONDS CPU [THRESHOLD_CYCLES]
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include "bench.hpp"

static double now() { timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return double(t.tv_sec) + double(t.tv_nsec) * 1e-9; }

int main(int argc, char **argv)
{
    const double secs = argc > 1 ? atof(argv[1]) : 5;
    const int cpu = argc > 2 ? atoi(argv[2]) : 1;
    const uint64_t threshold = argc > 3 ? strtoull(argv[3], nullptr, 10) : 2000;
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    if (pthread_setaffinity_np(pthread_self(), sizeof set, &set)) { fprintf(stderr, "no cpu %d\n", cpu); return 1; }
    uint64_t gaps = 0, lost = 0, big = 0, prev = cycles();
    const uint64_t begin = prev;
    for (const double end = now() + secs; now() < end; prev = cycles())     // the clock call itself is not counted
        for (int i = 0; i < 100000; i++) {
            const uint64_t c = cycles(), d = c - prev;
            if (d > threshold) { gaps++; lost += d; if (d > big) big = d; }
            prev = c;
        }
    printf("NOISE linux cpu=%d seconds=%.0f gaps=%lu longest=%lu ppm=%lu\n", cpu, secs, gaps, big, lost * 1000000 / (prev - begin));
    return 0;
}
