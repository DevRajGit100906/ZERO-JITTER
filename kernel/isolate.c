/* Isolation is a set of small refusals, each enforced where the decision is made. This
 * file holds the configuration and the deferred-work queue; the rest lives in:
 *
 *   sched.c  unpinned threads are never placed on an isolated hart, and isolated harts
 *            neither steal work nor have it stolen
 *   plic.c   devices interrupt hart 0 only
 *   timer.c  one runnable thread means no tick; all sleepers are hart 0's business
 *   vm.c     a pinned address space cannot be unmapped, so it is never shot down
 *   here     kernel work that can wait is queued to hart 0, whoever queued it */
#include "kernel.h"

u32 isolated_mask;

void isolate_init(void)
{
    u32 all = (1u << machine.ncpu) - 1;
    isolated_mask = bootarg_cpulist("isolate") & all & ~1u;     /* someone must keep house */
    for (int i = 0; i < machine.ncpu; i++) cpus[i].isolated = isolated_mask >> i & 1;
}

#define NWORK 256
static struct {
    struct spinlock lock;
    struct waitq wq;
    struct { void (*fn)(void *); void *arg; } q[NWORK];
    u32 head, tail;
} work;

static void kworker(void *arg)
{
    (void)arg;
    for (;;) {
        spin_lock(&work.lock);
        while (work.head == work.tail) wq_sleep(&work.wq, &work.lock);
        void (*fn)(void *) = work.q[work.head % NWORK].fn;
        void *a = work.q[work.head++ % NWORK].arg;
        spin_unlock(&work.lock);
        fn(a);
    }
}

void defer_init(void)
{
    spin_init(&work.lock, "work");
    wq_init(&work.wq, "work.wq");
    kthread_create(kworker, NULL, "kworker", 1);
}

void defer(void (*fn)(void *), void *arg)
{
    spin_lock(&work.lock);
    if (work.tail - work.head == NWORK) panic("deferred-work queue full");
    work.q[work.tail % NWORK].fn = fn;
    work.q[work.tail++ % NWORK].arg = arg;
    wq_wake(&work.wq, 1);
    spin_unlock(&work.lock);
}
