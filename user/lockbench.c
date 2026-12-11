/* Handoff latency and throughput of the spin, ticket and MCS locks on 1 to 4 harts,
 * one pinned thread each (OSTEP 28). A handoff is timed from the holder's release to
 * the next hart's entry; the same hart getting the lock again is not a handoff. */
#include "ulib.h"
#include "zj/locks.h"

enum { SPIN, TICKET, MCS, NLOCK };
static const char *const name[] = { "spin", "ticket", "mcs" };
#define ITERS 20000
#define MAXT 8
static struct zj_spin ls __attribute__((aligned(64)));
static struct zj_ticket lt __attribute__((aligned(64)));
static struct zj_mcs lm __attribute__((aligned(64)));
static volatile uint64_t released_at __attribute__((aligned(64)));
static volatile int last_owner;
static volatile uint64_t count;
static uint32_t hand[MAXT][ITERS], nhand[MAXT], all[MAXT * ITERS];
static volatile int ready, go, kind, nthreads;

static void worker(void *arg)
{
    int me = (int)(long)arg;
    struct zj_mcs_node node;
    if (affinity(1u << me)) die("lockbench: cannot run on cpu %d\n", me);
    uint32_t n = 0;
    __atomic_fetch_add(&ready, 1, __ATOMIC_SEQ_CST);
    while (!__atomic_load_n(&go, __ATOMIC_ACQUIRE)) cpu_relax();
    for (int i = 0; i < ITERS; i++) {
        if (kind == SPIN) zj_spin_lock(&ls); else if (kind == TICKET) zj_ticket_lock(&lt); else zj_mcs_lock(&lm, &node);
        uint64_t now = rdcycle();
        if (last_owner != me && released_at && now > released_at) hand[me][n++] = (uint32_t)(now - released_at);
        last_owner = me;
        count++;
        released_at = rdcycle();
        if (kind == SPIN) zj_spin_unlock(&ls); else if (kind == TICKET) zj_ticket_unlock(&lt); else zj_mcs_unlock(&lm, &node);
        for (int k = 0; k < 20; k++) cpu_relax();
    }
    nhand[me] = n;
}

int main(void)
{
    struct zj_sysinfo s;
    sysinfo(&s);
    printf("%-7s %5s %10s %9s %10s %10s %11s\n", "lock", "harts", "ops/ms", "handoffs", "p50 cyc", "p99 cyc", "max cyc");
    for (kind = 0; kind < NLOCK; kind++)
        for (nthreads = 1; nthreads <= (int)s.ncpu && nthreads <= MAXT; nthreads++) {
            ready = go = 0; count = 0; released_at = 0; last_owner = -1;
            for (long i = 0; i < nthreads; i++) if (thread(worker, (void *)i, 16384) < 0) die("lockbench: no thread\n");
            while (__atomic_load_n(&ready, __ATOMIC_ACQUIRE) != nthreads) sleep_ms(1);
            uint64_t t = rdtime();
            __atomic_store_n(&go, 1, __ATOMIC_RELEASE);
            for (int i = 0; i < nthreads; i++) wait(0);
            t = rdtime() - t;
            if (count != (uint64_t)nthreads * ITERS) die("LOCKBENCH FAIL: %s lost updates: %lu\n", name[kind], count);
            uint32_t n = 0;
            for (int i = 0; i < nthreads; i++) { memcpy(&all[n], hand[i], nhand[i] * 4); n += nhand[i]; }
            sort_u32(all, n);
            printf("%-7s %5d %10lu %9u %10u %10u %11u\n", name[kind], nthreads, count * s.timebase / 1000 / (t ? t : 1), n,
                   n ? all[n / 2] : 0, n ? all[(uint64_t)n * 99 / 100] : 0, n ? all[n - 1] : 0);
        }
    printf("LOCKBENCH PASS\n");
    return 0;
}
