/* Three spinlocks with one job, so they can be compared (OSTEP 28). Shared by the
 * kernel's self-test and user/lockbench.c.
 *
 * RVWMO promises no ordering for free: .aq on the acquiring access stops the
 * critical section floating up, .rl on the releasing one stops it sinking down. */
#ifndef ZJ_LOCKS_H
#define ZJ_LOCKS_H
#include <stdint.h>

static inline void zj_relax(void) { __asm__ volatile("nop" ::: "memory"); }

static inline uint32_t zj_swap_acquire(volatile uint32_t *p, uint32_t v)
{
    uint32_t old;
    __asm__ volatile("amoswap.w.aq %0, %2, %1" : "=r"(old), "+A"(*p) : "r"(v) : "memory");
    return old;
}
static inline void zj_swap_release0(volatile uint32_t *p)
{
    __asm__ volatile("amoswap.w.rl zero, zero, %0" : "+A"(*p) :: "memory");
}

/* Test-and-test-and-set: whoever's swap lands first wins. Cheap and unfair. */
struct zj_spin { volatile uint32_t v; };
static inline void zj_spin_lock(struct zj_spin *l)
{
    while (zj_swap_acquire(&l->v, 1))
        while (l->v) zj_relax();            /* wait on a read, not by bouncing the line */
}
static inline void zj_spin_unlock(struct zj_spin *l) { zj_swap_release0(&l->v); }

/* Ticket: first come, first served, but every waiter watches the same line. */
struct zj_ticket { volatile uint32_t next, serving; };
static inline void zj_ticket_lock(struct zj_ticket *l)
{
    uint32_t t = __atomic_fetch_add(&l->next, 1, __ATOMIC_RELAXED);
    while (__atomic_load_n(&l->serving, __ATOMIC_ACQUIRE) != t) zj_relax();
}
static inline void zj_ticket_unlock(struct zj_ticket *l)
{
    __atomic_store_n(&l->serving, l->serving + 1, __ATOMIC_RELEASE);
}

/* MCS: a queue of waiters, each spinning on its own cache line. */
struct zj_mcs_node { struct zj_mcs_node *volatile next; volatile uint32_t wait; } __attribute__((aligned(64)));
struct zj_mcs { struct zj_mcs_node *volatile tail; };
static inline void zj_mcs_lock(struct zj_mcs *l, struct zj_mcs_node *me)
{
    me->next = 0;
    me->wait = 1;
    struct zj_mcs_node *prev = __atomic_exchange_n(&l->tail, me, __ATOMIC_ACQ_REL);
    if (!prev) return;
    __atomic_store_n(&prev->next, me, __ATOMIC_RELEASE);
    while (__atomic_load_n(&me->wait, __ATOMIC_ACQUIRE)) zj_relax();
}
static inline void zj_mcs_unlock(struct zj_mcs *l, struct zj_mcs_node *me)
{
    struct zj_mcs_node *next = __atomic_load_n(&me->next, __ATOMIC_ACQUIRE);
    if (!next) {
        struct zj_mcs_node *expect = me;
        if (__atomic_compare_exchange_n(&l->tail, &expect, (struct zj_mcs_node *)0, 0,
                                        __ATOMIC_RELEASE, __ATOMIC_RELAXED)) return;
        while (!(next = __atomic_load_n(&me->next, __ATOMIC_ACQUIRE))) zj_relax();  /* mid-enqueue */
    }
    __atomic_store_n(&next->wait, 0, __ATOMIC_RELEASE);
}
#endif
