/* Does isolation hold when something pushes on it? Boot with isolate=1-3. */
#include "ulib.h"

#define CHECK(c) do { if (!(c)) die("ISOTEST FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } while (0)

static volatile int stop, napping, naps;
static volatile uint64_t spins;
static void spinner(void *a) { (void)a; CHECK(affinity(2) == 0); while (!stop) spins++; }
static void napper(void *a)
{
    (void)a;
    CHECK(affinity(2) == 0);
    for (int i = 0; i < 40; i++) { sleep_ms(5); naps++; }
    napping = 0;
}
static uint64_t traps(int cpu) { struct zj_hartstat h; hartstat(cpu, &h); return h.traps; }
static int ticking(int cpu) { struct zj_hartstat h; hartstat(cpu, &h); return (int)h.tick_on; }

int main(void)
{
    struct zj_sysinfo s; struct zj_psinfo p; struct zj_hartstat h;
    sysinfo(&s);
    if (!(s.isolated_mask & 2) || s.tick_mode != 2) die("isotest: boot with isolate=1-3 tick=full\n");

    /* 1. Twelve busy processes, and not one of them placed on an isolated hart. */
    int kids[12];
    for (int i = 0; i < 12; i++) { kids[i] = fork(); if (!kids[i]) for (;;) cpu_relax(); }
    for (int round = 0; round < 20; round++) {
        sleep_ms(10);
        for (int i = 0; psinfo(i, &p) >= 0; i++)
            for (int k = 0; k < 12; k++) if (p.pid == kids[k]) CHECK(!(s.isolated_mask >> p.cpu & 1));
    }
    for (int i = 0; i < 12; i++) kill(kids[i]);
    for (int i = 0; i < 12; i++) wait(0);
    printf("  PASS unpinned work stays off isolated harts\n");

    /* 2. One pinned thread: no tick, no traps at all. */
    CHECK(affinity(1) == 0);
    int a = thread(spinner, 0, 16384);
    sleep_ms(50);
    uint64_t t = traps(1);
    sleep_ms(300);
    CHECK(traps(1) == t && !ticking(1));
    printf("  PASS one thread runs untouched: 0 traps in 300 ms\n");

    /* 3. A second thread keeps waking on the same hart. The first must notice every time,
     *    which takes an IPI and a restarted tick, because nothing else would interrupt it. */
    napping = 1;
    int b = thread(napper, 0, 16384);
    uint64_t begin = now_us();
    while (napping) { sleep_ms(5); if (now_us() - begin > 5000000) die("ISOTEST FAIL the second thread starved: %d naps\n", naps); }
    hartstat(1, &h);
    CHECK(naps == 40 && h.ipi > 0 && h.ticks > 0);
    printf("  PASS a second thread brings the tick back: 40 naps in %lu ms\n", (now_us() - begin) / 1000);

    /* 4. And when it has gone, so has the tick. */
    join(b);
    sleep_ms(50);
    t = traps(1);
    uint64_t sp = spins;
    sleep_ms(300);
    CHECK(traps(1) == t && !ticking(1) && spins != sp);
    printf("  PASS the tick stops again\n");
    stop = 1;
    join(a);

    /* 5. Devices only ever interrupted hart 0. */
    for (unsigned i = 1; i < s.ncpu; i++) { hartstat((int)i, &h); CHECK(h.external == 0); }
    printf("  PASS no device interrupt reached an isolated hart\nISOTEST PASS\n");
    return 0;
}
