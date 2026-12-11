/* One mix of jobs, run on one hart under whichever policy was chosen at boot, and
 * OSTEP's two metrics for each: turnaround (finish - arrival) and response (first run -
 * arrival). Compare sched=rr, mlfq and stride. */
#include "ulib.h"

static volatile unsigned sink;
static unsigned per_us;
static void calibrate(void)                     /* loop iterations per microsecond, from the best of 20 */
{
    uint64_t best = ~0UL;
    for (int k = 0; k < 20; k++) {
        uint64_t t = rdtime();
        for (int i = 0; i < 20000; i++) sink += (unsigned)i;
        t = rdtime() - t;
        if (t && t < best) best = t;
    }
    per_us = (unsigned)(20000 * (timebase() / 1000000) / best);
    if (!per_us) per_us = 1;
}
static void burn_us(uint64_t us) { for (uint64_t i = us * per_us; i; i--) sink += (unsigned)i; }

enum kind { CPU, IO, SHORT, GAMER, NKIND };
static const char *const name[] = { "cpu-bound", "i/o-like", "interactive", "gamer" };
static const struct { enum kind k; unsigned arrive_ms; } jobs[] = {
    { CPU, 0 }, { CPU, 0 }, { GAMER, 0 }, { IO, 0 }, { IO, 10 }, { SHORT, 100 }, { SHORT, 200 }, { SHORT, 300 }, { SHORT, 400 },
};
#define N (int)(sizeof jobs / sizeof jobs[0])

static void body(enum kind k)
{
    if (k == CPU) burn_us(400000);
    if (k == IO) for (int i = 0; i < 40; i++) { burn_us(500); sleep_ms(10); }
    if (k == SHORT) burn_us(4000);
    if (k == GAMER) for (int i = 0; i < 100; i++) { burn_us(4000); yield(); }   /* yields just before a slice ends */
}

int main(void)
{
    struct zj_sysinfo s; struct zj_procstat st, all[N]; int pid[N], status;
    sysinfo(&s);
    calibrate();
    affinity(1);                                /* everyone inherits hart 0 */
    uint64_t t0 = rdtime();
    for (int i = 0; i < N; i++) {
        long wait_ms = (long)jobs[i].arrive_ms - (long)((rdtime() - t0) * 1000 / s.timebase);
        if (wait_ms > 0) sleep_ms((unsigned)wait_ms);
        pid[i] = fork();
        if (pid[i] == 0) { body(jobs[i].k); exit(0); }
    }
    for (int i = 0; i < N; i++) {
        int p = waitstat(&status, &st);
        for (int j = 0; j < N; j++) if (pid[j] == p) all[j] = st;
    }
    printf("policy %s, one hart\n%-12s %10s %14s %12s %8s %9s\n", s.sched, "job", "arrive ms", "turnaround ms", "response ms", "cpu ms", "switches");
    uint64_t turn[NKIND] = { 0 }, resp[NKIND] = { 0 }, cnt[NKIND] = { 0 };
    for (int i = 0; i < N; i++) {
        uint64_t ta = all[i].finished - all[i].created, r = all[i].first_run - all[i].created;
        printf("%-12s %10lu %14lu %10lu.%lu %8lu %9lu\n", name[jobs[i].k], (all[i].created - t0) * 1000 / s.timebase, ta * 1000 / s.timebase,
               r * 1000 / s.timebase, r * 10000 / s.timebase % 10, (all[i].utime + all[i].stime) * 1000 / s.timebase, all[i].switches);
        turn[jobs[i].k] += ta; resp[jobs[i].k] += r; cnt[jobs[i].k]++;
    }
    for (int k = 0; k < NKIND; k++)
        printf("WORKLOAD %s %s turnaround_us=%lu response_us=%lu\n", s.sched, name[k],
               turn[k] / cnt[k] * 1000000 / s.timebase, resp[k] / cnt[k] * 1000000 / s.timebase);
    return 0;
}
