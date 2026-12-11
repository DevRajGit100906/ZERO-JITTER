/* Multi-level feedback queue, with OSTEP chapter 8's five rules:
 *   1. the highest non-empty level runs
 *   2. threads on one level take turns
 *   3. new work starts at the top
 *   4. using up a level's allotment moves you down, however many times you gave up the
 *      hart on the way, so yielding just before the slice ends buys nothing
 *   5. every BOOST_MS everyone returns to the top, so nobody starves and a job that
 *      turns interactive is noticed */
#include "../kernel.h"

#define LEVELS 4
#define BOOST_MS 1000
static const u32 slice_ms[LEVELS] = { 5, 10, 20, 40 };
static const u32 allot_ms[LEVELS] = { 10, 40, 160, 0 };     /* the bottom has no limit */

static u64 epoch_now(void) { return rdtime() / ms_to_time(BOOST_MS); }

/* Rule 5, applied lazily: a thread from an older epoch is treated as boosted. */
static void refresh(struct proc *p, u64 epoch)
{
    if (p->epoch != epoch) { p->epoch = epoch; p->level = 0; p->allot = 0; }
}
static void boost(struct rq *rq)
{
    u64 e = epoch_now();
    if (rq->boost_epoch == e) return;
    rq->boost_epoch = e;
    for (int l = 1; l < LEVELS; l++)
        while (!list_empty(&rq->q[l])) {
            struct proc *p = container_of(rq->q[l].next, struct proc, rqn);
            list_del(&p->rqn);
            refresh(p, e);
            list_add_tail(&rq->q[0], &p->rqn);
        }
}

static void enqueue(struct rq *rq, struct proc *p, bool wakeup)
{
    (void)wakeup;
    boost(rq);
    refresh(p, rq->boost_epoch);
    list_add_tail(&rq->q[p->level], &p->rqn);
}
static void dequeue(struct rq *rq, struct proc *p) { (void)rq; list_del(&p->rqn); }
static struct proc *pick(struct rq *rq)
{
    boost(rq);
    for (int l = 0; l < LEVELS; l++)
        if (!list_empty(&rq->q[l])) return container_of(rq->q[l].next, struct proc, rqn);
    return NULL;
}
static void charge(struct rq *rq, struct proc *p, u64 ran)
{
    (void)rq;
    refresh(p, epoch_now());
    p->allot += ran;
    if (p->level < LEVELS - 1 && p->allot >= ms_to_time(allot_ms[p->level])) { p->level++; p->allot = 0; }
}
static bool tick(struct rq *rq, struct proc *p, u64 ran)
{
    int was = p->level;
    charge(rq, p, ran);
    boost(rq);
    for (int l = 0; l < p->level; l++) if (!list_empty(&rq->q[l])) return true;
    return rq->nr > 0 && (p->level != was || p->slice >= ms_to_time(slice_ms[p->level]));
}
static bool preempts(struct proc *cur, struct proc *woken) { return woken->level < cur->level; }

const struct sched_policy sched_mlfq = { "mlfq", enqueue, dequeue, pick, tick, charge, preempts };
