// The Linux build of user/engine.cpp: same book, same stream, same loop, same report.
//
//   engine [n=1000000] [seed=1] [rate=0] [producer=-1] [cpu=-1] [lat=N] [huge=0|1] [mlock=0|1]
//          [label=linux] [events=FILE]
//
// cpu and producer pin the two threads; -1 leaves them to the scheduler.
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <new>
#include <thread>
#include "bench.hpp"

using namespace me;

static const char *option(int argc, char **argv, const char *key, const char *dflt)
{
    size_t k = strlen(key);
    for (int i = 1; i < argc; i++) if (!strncmp(argv[i], key, k) && argv[i][k] == '=') return argv[i] + k + 1;
    return dflt;
}
static long long number(int argc, char **argv, const char *key, long long d)
{
    const char *s = option(argc, argv, key, nullptr);
    return s ? atoll(s) : d;
}

static bool huge;
static void *alloc(size_t n)                                // fresh zeroed pages, optionally 2 MiB ones
{
    n = (n + (2u << 20) - 1) & ~size_t((2u << 20) - 1);
    void *p = mmap(nullptr, n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | (huge ? MAP_HUGETLB : 0), -1, 0);
    if (p == MAP_FAILED) { perror(huge ? "mmap (are enough huge pages reserved in vm.nr_hugepages?)" : "mmap"); exit(1); }
    return p;
}
void *operator new[](size_t n) { return n > 65536 ? alloc(n) : malloc(n); }     // the book's arrays
void operator delete[](void *) noexcept {}
void operator delete[](void *, size_t) noexcept {}

static void pin_to(int cpu)
{
    if (cpu < 0) return;
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    if (int e = pthread_setaffinity_np(pthread_self(), sizeof set, &set)) { fprintf(stderr, "cpu %d: %s\n", cpu, strerror(e)); exit(1); }
}
static double now() { timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return double(t.tv_sec) + double(t.tv_nsec) * 1e-9; }

static uint32_t crc(uint32_t c, const void *p, size_t n)
{
    static uint32_t t[256];
    if (!t[255]) for (uint32_t i = 0; i < 256; i++) { uint32_t v = i; for (int k = 0; k < 8; k++) v = v & 1 ? (v >> 1) ^ 0x82F63B78 : v >> 1; t[i] = v; }
    const unsigned char *b = static_cast<const unsigned char *>(p);
    for (c = ~c; n--; b++) c = t[(c ^ *b) & 0xff] ^ (c >> 8);
    return ~c;
}

int main(int argc, char **argv)
{
    const uint64_t n = uint64_t(number(argc, argv, "n", 1000000)), seed = uint64_t(number(argc, argv, "seed", 1));
    const uint64_t rate = uint64_t(number(argc, argv, "rate", 0));
    const uint64_t nlat = uint64_t(number(argc, argv, "lat", n < 1000000 ? (long long)n : 1000000));
    const int cpu = int(number(argc, argv, "cpu", -1)), producer = int(number(argc, argv, "producer", -1));
    const char *label = option(argc, argv, "label", "linux"), *path = option(argc, argv, "events", nullptr);
    huge = number(argc, argv, "huge", 0);
    if (number(argc, argv, "mlock", 0) && mlockall(MCL_CURRENT | MCL_FUTURE)) { perror("mlockall"); return 1; }
    FILE *f = path ? fopen(path, "wb") : nullptr;
    if (path && !f) { perror(path); return 1; }

    const OrderBook::Config cfg;
    Shared *s = new (alloc(sizeof(Shared))) Shared;
    OrderBook *book = new OrderBook(cfg);
    Stream *stream = new Stream(seed, cfg);
    s->total = n;
    s->nlat = nlat < n ? nlat : n;
    s->lat = new uint32_t[nlat + 1]; s->svc = new uint32_t[nlat + 1]; s->pub = new uint64_t[nlat + 1];

    std::thread engine([&] { pin_to(cpu); engine_loop(*s, *book); });
    pin_to(producer);
    while (!__atomic_load_n(&s->engine_ready, __ATOMIC_ACQUIRE)) spin_pause();
    calibrate(*s);
    uint64_t c0 = cycles();
    for (double t = now(); now() - t < 0.02;) spin_pause();
    const uint64_t hz = (cycles() - c0) * 50;

    uint64_t nevents = 0; uint32_t ecrc = 0;
    const double t0 = now();
    produce(*s, *stream, rate ? hz / rate : 0, [](const Command *, uint32_t) {}, [&](const Event *e, uint32_t k) {
        nevents += k;
        ecrc = crc(ecrc, e, k * sizeof *e);
        if (f && fwrite(e, sizeof *e, k, f) != k) { perror("write"); exit(1); }
    });
    const double secs = now() - t0;
    __atomic_store_n(&s->stop, 1u, __ATOMIC_RELEASE);
    engine.join();
    if (f && fclose(f)) { perror("close"); return 1; }

    printf("engine: %lu orders, %lu events in %.0f ms (%.0f orders/s), %u resting (peak %u)\n", n, nevents, secs * 1e3, double(n) / secs, s->resting, s->peak);
    printf("ENGINE label=%s n=%lu seed=%lu events=%lu event_crc=%08x digest=%016lx\n", label, n, seed, nevents, ecrc, s->digest);
    if (uint64_t m = s->nlat) {
        printf("clock: %lu MHz, cores differ by %ld cycles, round trip %lu\n", hz / 1000000, s->clock_offset, s->clock_rtt);
        uint32_t *tmp = new uint32_t[m];
        me::sort(s->lat, m, tmp); me::sort(s->svc, m, tmp);
        report(label, "latency", s->lat, m, printf);
        report(label, "service", s->svc, m, printf);
    }
    return 0;
}
