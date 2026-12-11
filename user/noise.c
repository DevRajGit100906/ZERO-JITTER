/* The noise benchmark (cf. Linux's osnoise and sysjitter): a pinned loop reads the cycle
 * counter and records every gap too long to be the loop itself. Each gap is something
 * that took the hart away.
 *
 *   noise SECONDS CPU [THRESHOLD_CYCLES]
 *
 * The parent, on hart 0, reads the isolated hart's trap counters around the run, so
 * looking does not disturb it. Under QEMU believe the trap counts and not the gaps: the
 * host steals time of its own, which no kernel running here can see or prevent. */
#include "ulib.h"

#define MAXGAP 65536
#define NTRACE 16384
static struct { uint64_t at, len; } gap[MAXGAP];
static struct zj_trace tr[NTRACE];
static volatile int state;                      /* 0 starting, 1 pinned, 2 go, 3 finished, 4 may exit */
static volatile uint64_t ngaps, min_gap = ~0UL, t_begin, t_end;
static int cpu;
static uint64_t secs, threshold;

static void loop(void *a)
{
    (void)a;
    if (affinity(1u << cpu)) die("noise: no cpu %d\n", cpu);
    state = 1;
    while (state != 2) cpu_relax();
    uint64_t end = rdtime() + secs * timebase(), prev = rdcycle(), g = 0, lo = ~0UL;
    t_begin = prev;
    while (rdtime() < end) {
        for (int i = 0; i < 1000; i++) {
            uint64_t now = rdcycle(), d = now - prev;
            if (d < lo) lo = d;
            if (d > threshold) { if (g < MAXGAP) { gap[g].at = prev; gap[g].len = d; } g++; }
            prev = now;
        }
    }
    t_end = prev; ngaps = g; min_gap = lo;
    state = 3;
    while (state != 4) cpu_relax();             /* do not trap until the counters have been read */
}

int main(int argc, char **argv)
{
    struct zj_hartstat a, b, h0, h1; struct zj_sysinfo s;
    secs = argc > 1 ? (uint64_t)atoi(argv[1]) : 5;
    cpu = argc > 2 ? (int)atoi(argv[2]) : 1;
    threshold = argc > 3 ? (uint64_t)atoi(argv[3]) : 2000;
    affinity(1);
    sysinfo(&s);
    timebase();
    int t = thread(loop, 0, 16384);
    if (t < 0) die("noise: no thread\n");
    while (state != 1) sleep_ms(1);
    if (pin(0, 0)) die("noise: cannot pin memory\n");
    sleep_ms(20);                               /* let the hart settle into having one thread */
    hartstat(cpu, &a); hartstat(0, &h0);
    state = 2;
    while (state != 3) sleep_ms(50);
    hartstat(cpu, &b); hartstat(0, &h1);
    state = 4;
    join(t);

    uint64_t total = t_end - t_begin, lost = 0, big = 0, kept = ngaps < MAXGAP ? ngaps : MAXGAP, explained = 0;
    for (uint64_t i = 0; i < kept; i++) { lost += gap[i].len; if (gap[i].len > big) big = gap[i].len; }
    printf("cpu %d%s for %lu s, tick=%s hz=%lu, threshold %lu cycles\n", cpu, a.isolated ? " (isolated)" : "", secs,
           s.tick_mode == 0 ? "periodic" : s.tick_mode == 1 ? "idle" : "full", s.hz, threshold);
    printf("  traps on cpu %d: %lu (timer %lu, ipi %lu, device %lu, fault %lu, ecall %lu), shootdowns %lu, switches %lu\n", cpu,
           b.traps - a.traps, b.timer - a.timer, b.ipi - a.ipi, b.external - a.external, b.faults - a.faults,
           b.ecalls - a.ecalls, b.shootdowns - a.shootdowns, b.switches - a.switches);
    printf("  traps on cpu 0 meanwhile: %lu (timer %lu, ecall %lu)\n", h1.traps - h0.traps, h1.timer - h0.timer, h1.ecalls - h0.ecalls);
    printf("  gaps: %lu, longest %lu cycles, %lu parts per million of the run; the loop itself takes %lu cycles\n",
           ngaps, big, total ? lost * 1000000 / total : 0, min_gap);

    int n = trace_read(cpu, tr, NTRACE);        /* which of those gaps does a trap explain? */
    for (uint64_t i = 0, k = 0; i < kept; i++) {        /* both lists are in time order */
        while (k < (uint64_t)n && tr[k].cycle < gap[i].at) k++;
        if (k < (uint64_t)n && tr[k].cycle < gap[i].at + gap[i].len) explained++;
    }
    printf("  gaps with a trap inside: %lu of %lu\n", explained, kept);
    printf("NOISE tick=%u isolated=%u traps=%lu gaps=%lu\n", s.tick_mode, a.isolated, b.traps - a.traps, ngaps);
    return a.isolated && s.tick_mode == 2 && b.traps != a.traps;
}
