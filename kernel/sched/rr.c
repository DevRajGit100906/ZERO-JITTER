/* Round robin: one queue, one slice each, no opinions. The baseline. */
#include "../kernel.h"

#define SLICE_MS 10

static void enqueue(struct rq *rq, struct proc *p, bool wakeup) { (void)wakeup; list_add_tail(&rq->q[0], &p->rqn); }
static void dequeue(struct rq *rq, struct proc *p) { (void)rq; list_del(&p->rqn); }
static struct proc *pick(struct rq *rq)
{
    return list_empty(&rq->q[0]) ? NULL : container_of(rq->q[0].next, struct proc, rqn);
}
static bool tick(struct rq *rq, struct proc *p, u64 ran)
{
    (void)ran;
    return rq->nr > 0 && p->slice >= ms_to_time(SLICE_MS);
}
static void charge(struct rq *rq, struct proc *p, u64 ran) { (void)rq; (void)p; (void)ran; }
static bool preempts(struct proc *cur, struct proc *woken) { (void)cur; (void)woken; return false; }

const struct sched_policy sched_rr = { "rr", enqueue, dequeue, pick, tick, charge, preempts };
