/* The scheduler's mechanism: per-hart run queues, placement, stealing, idling and the
 * switch itself. What to run next is the policy's decision (rr.c, mlfq.c, stride.c),
 * chosen at boot with sched=.
 *
 * Lock order is p->lock, then a run queue. Never two run queues at once. */
#include "../kernel.h"

void swtch(struct context *old, struct context *new);
void fp_save(u64 *), fp_restore(u64 *);

const struct sched_policy *policy = &sched_rr;
u32 online_mask;

void sched_init(void)
{
    char v[16];
    if (!bootarg("sched", v, sizeof v)) return;
    const struct sched_policy *all[] = { &sched_rr, &sched_mlfq, &sched_stride };
    for (size_t i = 0; i < ARRAY_LEN(all); i++) if (!strcmp(v, all[i]->name)) policy = all[i];
}

/* ---------- placement ---------- */
static u32 load_of(struct cpu *c) { return READ_ONCE(c->rq.nr) + (READ_ONCE(c->proc) != NULL); }

/* The least loaded hart the thread may use, staying put on a tie for its cache. The
 * default affinity leaves isolated harts out, so only an explicit pin reaches one. */
static int place(struct proc *p)
{
    u32 ok = p->affinity & READ_ONCE(online_mask);
    if (!ok) ok = 1;
    int best = -1;
    for (int i = 0; i < machine.ncpu; i++) {
        if (!(ok >> i & 1)) continue;
        if (best < 0 || load_of(&cpus[i]) < load_of(&cpus[best]) ||
            (i == p->cpu && load_of(&cpus[i]) == load_of(&cpus[best]))) best = i;
    }
    return best;
}

static void rq_remove(struct rq *rq, struct proc *p)
{
    policy->dequeue(rq, p);
    list_del(&p->alln);
    p->onrq = false;
    rq->nr--;
}

/* Put a RUNNABLE thread on a queue and make sure that hart will notice. Holds p->lock. */
void sched_enqueue(struct proc *p, bool wakeup)
{
    int cpu = place(p);
    struct cpu *c = &cpus[cpu], *me = mycpu();
    spin_lock(&c->rq.lock);
    p->cpu = cpu;
    p->onrq = true;
    list_add_tail(&c->rq.all, &p->alln);
    c->rq.nr++;
    policy->enqueue(&c->rq, p, wakeup);
    /* A ticking hart will find it by itself. One that is idle or has stopped its tick
     * has to be told: that IPI is what restarts the tick on an isolated hart. */
    bool kick = READ_ONCE(c->idle) || !c->tick_on;
    struct proc *cur = READ_ONCE(c->proc);
    if (cur && cur != p && wakeup && policy->preempts(cur, p)) { WRITE_ONCE(c->need_resched, true); kick = true; }
    spin_unlock(&c->rq.lock);
    if (!kick) return;
    if (c == me) timer_update();
    else ipi_send(cpu, IPI_RESCHED);
}

/* ---------- choosing ---------- */
static struct proc *take_local(struct cpu *c)
{
    spin_lock(&c->rq.lock);
    struct proc *p = c->rq.nr ? policy->pick(&c->rq) : NULL;
    if (p) rq_remove(&c->rq, p);
    spin_unlock(&c->rq.lock);
    return p;
}

/* An idle hart takes a waiting thread from the longest queue. Isolated harts are out of
 * it in both directions, or the isolation would be a fiction. */
static struct proc *steal(struct cpu *c)
{
    if (c->isolated) return NULL;
    struct cpu *victim = NULL;
    for (int i = 0; i < machine.ncpu; i++) {
        struct cpu *o = &cpus[i];
        if (o == c || !o->online || o->isolated || !READ_ONCE(o->rq.nr)) continue;
        if (!victim || o->rq.nr > victim->rq.nr) victim = o;
    }
    if (!victim) return NULL;
    struct proc *found = NULL;
    spin_lock(&victim->rq.lock);
    for (struct list *l = victim->rq.all.next; l != &victim->rq.all; l = l->next) {
        struct proc *p = container_of(l, struct proc, alln);
        if (p->affinity >> c->id & 1) { found = p; rq_remove(&victim->rq, p); break; }
    }
    spin_unlock(&victim->rq.lock);
    return found;
}

static void idle(struct cpu *c)
{
    WRITE_ONCE(c->idle, true);
    mb();                                       /* a waker either sees idle, or we see its thread */
    spin_lock(&c->rq.lock);
    bool empty = c->rq.nr == 0;
    spin_unlock(&c->rq.lock);
    if (empty) {
        timer_update();                         /* tickless idle: the next event only */
        u64 t = rdtime();
        wfi();                                  /* wakes on a pending interrupt even with SIE off */
        c->st.idle_time += rdtime() - t;
    }
    WRITE_ONCE(c->idle, false);
    intr_on();                                  /* take whatever woke us */
    __asm__ volatile("nop");
    intr_off();
}

/* ---------- switching ---------- */

/* Each hart's scheduler loop runs on its own stack. p->lock is held across swtch in
 * both directions, so no other hart can run p until its registers are saved. */
void scheduler(void)
{
    struct cpu *c = mycpu();
    for (;;) {
        intr_off();
        struct proc *p = take_local(c);
        if (!p) p = steal(c);
        if (!p) { idle(c); continue; }

        spin_lock(&p->lock);                    /* waits out the hart that queued it */
        ASSERT(p->state == RUNNABLE);
        u64 now = rdtime();
        if (!p->first_run) p->first_run = now;
        p->state = RUNNING;
        p->cpu = c->id;
        p->charged = p->last = now;
        p->slice = 0;
        p->nswitch++;
        c->st.switches++;
        WRITE_ONCE(c->need_resched, false);
        WRITE_ONCE(c->proc, p);
        timer_update();
        if (p->mm) mm_activate(p->mm);
        if (p->fp_live) fp_restore(p->fp);

        swtch(&c->ctx, &p->ctx);

        if (p->mm) mm_deactivate(p->mm);
        WRITE_ONCE(c->proc, NULL);
        if (p->state == RUNNABLE) sched_enqueue(p, false);
        spin_unlock(&p->lock);
    }
}

/* Leave the hart. The caller holds p->lock, and nothing else, and has set p->state. */
void sched(void)
{
    struct cpu *c = mycpu();
    struct proc *p = c->proc;
    ASSERT(spin_held(&p->lock) && c->noff == 1 && p->state != RUNNING && !intr_get());

    u64 now = rdtime();
    policy->charge(&c->rq, p, now - p->charged);
    p->stime += now - p->last;
    if (p->tf && (p->tf->sstatus & SR_FS) == SR_FS_DIRTY) {     /* only if user code touched them */
        fp_save(p->fp);
        p->tf->sstatus = (p->tf->sstatus & ~SR_FS) | SR_FS_CLEAN;
    }
    u64 cyc = rdcycle();
    bool intena = c->intena;
    swtch(&p->ctx, &c->ctx);
    mycpu()->intena = intena;                   /* maybe a different hart now */
    p->offcpu += rdcycle() - cyc;
}

void yield(void)
{
    struct proc *p = myproc();
    spin_lock(&p->lock);
    p->state = RUNNABLE;
    sched();
    spin_unlock(&p->lock);
}

/* From the timer interrupt, on a hart that is still ticking. */
bool sched_tick(void)
{
    struct cpu *c = mycpu();
    struct proc *p = c->proc;
    if (!p) return false;
    u64 now = rdtime(), ran = now - p->charged;
    p->charged = now;
    p->slice += ran;

    int idle_cpu = -1;
    spin_lock(&c->rq.lock);
    if (policy->tick(&c->rq, p, ran)) WRITE_ONCE(c->need_resched, true);
    if (c->rq.nr && !c->isolated)               /* work waiting here and a hart asleep elsewhere? */
        for (struct list *l = c->rq.all.next; l != &c->rq.all && idle_cpu < 0; l = l->next)
            for (int i = 0; i < machine.ncpu; i++)
                if (READ_ONCE(cpus[i].idle) && !cpus[i].isolated &&
                    (container_of(l, struct proc, alln)->affinity >> i & 1)) idle_cpu = i;
    spin_unlock(&c->rq.lock);
    if (idle_cpu >= 0) ipi_send(idle_cpu, IPI_RESCHED);         /* it will come and steal */
    return c->need_resched;
}
