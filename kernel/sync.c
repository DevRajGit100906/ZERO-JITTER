/* Blocking primitives. Everything here is a wait queue plus a little state.
 * Lock order: caller's lock -> waitq -> proc -> run queue. */
#include "kernel.h"

void wq_init(struct waitq *q, const char *name) { spin_init(&q->lock, name); list_init(&q->head); }

/* Sleep until woken, giving up lk meanwhile. The queue lock is taken before lk is
 * dropped, so a waker that holds lk cannot run in the gap: no lost wakeups. */
void wq_sleep(struct waitq *q, struct spinlock *lk)
{
    struct proc *p = myproc();
    spin_lock(&q->lock);
    spin_lock(&p->lock);
    list_add_tail(&q->head, &p->wqn);
    p->wq = q;
    p->state = SLEEPING;
    spin_unlock(lk);
    spin_unlock(&q->lock);
    sched();
    spin_unlock(&p->lock);
    spin_lock(lk);
}

int wq_wake(struct waitq *q, int n)
{
    int woke = 0;
    spin_lock(&q->lock);
    while (woke < n && !list_empty(&q->head)) {
        struct proc *p = container_of(q->head.next, struct proc, wqn);
        spin_lock(&p->lock);
        list_del(&p->wqn);
        p->wq = NULL;
        p->state = RUNNABLE;
        sched_enqueue(p, true);
        spin_unlock(&p->lock);
        woke++;
    }
    spin_unlock(&q->lock);
    return woke;
}

void sleep_init(struct sleeplock *l, const char *name)
{
    spin_init(&l->lk, name);
    wq_init(&l->wq, "sleeplock.wq");
    l->locked = false;
    l->owner = NULL;
}
void sleep_lock(struct sleeplock *l)
{
    spin_lock(&l->lk);
    while (l->locked) wq_sleep(&l->wq, &l->lk);
    l->locked = true;
    l->owner = myproc();
    spin_unlock(&l->lk);
}
void sleep_unlock(struct sleeplock *l)
{
    spin_lock(&l->lk);
    ASSERT(l->locked);
    l->locked = false;
    l->owner = NULL;
    wq_wake(&l->wq, 1);
    spin_unlock(&l->lk);
}

/* Condition variables carry no state: the caller re-checks its condition in a loop,
 * because between the signal and waking up somebody else may have run (Mesa). */
void cond_init(struct condvar *c, const char *name) { wq_init(&c->wq, name); }
void cond_wait(struct condvar *c, struct spinlock *l) { wq_sleep(&c->wq, l); }
void cond_signal(struct condvar *c) { wq_wake(&c->wq, 1); }
void cond_broadcast(struct condvar *c) { wq_wake(&c->wq, WAKE_ALL); }

void sem_init(struct semaphore *s, const char *name, i64 count)
{
    spin_init(&s->lk, name);
    wq_init(&s->wq, "sem.wq");
    s->count = count;
}
void sem_wait(struct semaphore *s)
{
    spin_lock(&s->lk);
    while (s->count <= 0) wq_sleep(&s->wq, &s->lk);
    s->count--;
    spin_unlock(&s->lk);
}
void sem_post(struct semaphore *s)
{
    spin_lock(&s->lk);
    s->count++;
    wq_wake(&s->wq, 1);
    spin_unlock(&s->lk);
}
