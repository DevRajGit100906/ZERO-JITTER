/* Stride scheduling (OSTEP chapter 9): proportional share by arithmetic. Running for t
 * advances a thread's pass by t / tickets, and the lowest pass runs next, so over time
 * everyone's pass stays level and CPU time divides in proportion to tickets. Billing
 * actual time rather than whole slices keeps that true for threads that stop early. */
#include "../kernel.h"

#define SLICE_MS 10
#define STRIDE1 (1UL << 16)

static void enqueue(struct rq *rq, struct proc *p, bool wakeup)
{
    (void)wakeup;
    /* A sleeper's pass falls behind. Without this it would return and own the hart
     * until it caught up. New arrivals and migrants start level for the same reason. */
    if (p->pass < rq->min_pass) p->pass = rq->min_pass;
    list_add_tail(&rq->q[0], &p->rqn);
}
static void dequeue(struct rq *rq, struct proc *p) { (void)rq; list_del(&p->rqn); }
static struct proc *pick(struct rq *rq)
{
    struct proc *best = NULL;
    for (struct list *l = rq->q[0].next; l != &rq->q[0]; l = l->next) {
        struct proc *p = container_of(l, struct proc, rqn);
        if (!best || p->pass < best->pass) best = p;
    }
    if (best && best->pass > rq->min_pass) rq->min_pass = best->pass;
    return best;
}
static void charge(struct rq *rq, struct proc *p, u64 ran) { (void)rq; p->pass += ran * STRIDE1 / p->tickets; }
static bool tick(struct rq *rq, struct proc *p, u64 ran)
{
    charge(rq, p, ran);
    return rq->nr > 0 && p->slice >= ms_to_time(SLICE_MS);
}
static bool preempts(struct proc *cur, struct proc *woken) { (void)cur; (void)woken; return false; }

const struct sched_policy sched_stride = { "stride", enqueue, dequeue, pick, tick, charge, preempts };
