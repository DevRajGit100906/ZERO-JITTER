/* RVWMO litmus tests: run a tiny two-hart race many times and count the outcomes that
 * only reordering can produce. With fences the count must be zero; without them RISC-V
 * permits it, and whether it shows up depends on the hardware underneath.
 *
 *   MP  message passing:  P0: x=1; y=1        P1: r1=y; r2=x      weak: r1=1, r2=0
 *   SB  store buffering:  P0: x=1; r1=y       P1: y=1; r2=x       weak: r1=0, r2=0
 *
 * QEMU turns our loads and stores into the host's. On x86, SB can appear (its store
 * buffer is real) and MP never should. Argument: iterations. */
#include "ulib.h"

static struct { volatile int v; char pad[60]; } x __attribute__((aligned(64))), y, r1, r2, round0, round1;
static volatile int test, fenced, iters;

static inline void ww(void)   { __asm__ volatile("fence w, w" ::: "memory"); }
static inline void rr(void)   { __asm__ volatile("fence r, r" ::: "memory"); }
static inline void full(void) { __asm__ volatile("fence rw, rw" ::: "memory"); }

static inline void side(int me, int t, int f)
{
    if (t == 0) {
        if (me == 0) { x.v = 1; if (f) ww(); y.v = 1; }
        else { int a = y.v; if (f) rr(); int b = x.v; r1.v = a; r2.v = b; }
    } else {
        if (me == 0) { x.v = 1; if (f) full(); r1.v = y.v; }
        else { y.v = 1; if (f) full(); r2.v = x.v; }
    }
}

static void partner(void *a)
{
    (void)a;
    affinity(2);
    const int t = test, f = fenced, n = iters;
    for (int i = 1; i <= n; i++) {
        while (__atomic_load_n(&round0.v, __ATOMIC_ACQUIRE) != i) ;
        side(1, t, f);
        __atomic_store_n(&round1.v, i, __ATOMIC_RELEASE);
    }
}

int main(int argc, char **argv)
{
    struct zj_sysinfo s;
    int bad = 0;
    iters = argc > 1 ? (int)atoi(argv[1]) : 1000000;
    sysinfo(&s);
    if (s.ncpu < 2) die("litmus: needs two harts\n");
    affinity(1);
    for (test = 0; test < 2; test++)
        for (fenced = 0; fenced < 2; fenced++) {
            const int t = test, f = fenced, n = iters;
            long weak = 0;
            round0.v = round1.v = 0;
            int tid = thread(partner, 0, 8192);
            for (int i = 1; i <= n; i++) {
                x.v = y.v = 0;
                __atomic_store_n(&round0.v, i, __ATOMIC_RELEASE);
                for (int d = i & 63; d; d--) cpu_relax();       /* vary the overlap */
                side(0, t, f);
                while (__atomic_load_n(&round1.v, __ATOMIC_ACQUIRE) != i) ;
                full();
                weak += t == 0 ? r1.v == 1 && r2.v == 0 : r1.v == 0 && r2.v == 0;
            }
            join(tid);
            printf("%s %-12s weak outcomes: %ld of %d\n", t ? "SB" : "MP", f ? "with fences" : "no fences", weak, n);
            if (f && weak) bad = 1;
        }
    printf("LITMUS %s\n", bad ? "FAIL: a fenced test showed a weak outcome" : "PASS");
    return bad;
}
