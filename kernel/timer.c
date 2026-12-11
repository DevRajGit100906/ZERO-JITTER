/* Timekeeping. The time CSR is the clock and never stops; the tick is only there to
 * preempt, so it can go away whenever there is nobody to preempt in favour of.
 *
 *   tick=periodic  every hart ticks at hz= forever (the baseline)
 *   tick=idle      idle harts stop ticking
 *   tick=full      so do isolated harts with a single runnable thread (the default)
 *
 * Sleep timers live in one sorted list that only hart 0 services, so a sleeper
 * anywhere never causes a timer interrupt on an isolated hart. */
#include "kernel.h"

enum tick_mode tick_mode = TICK_FULL;
u32 tick_hz = 1000;
u64 boot_time;
static u64 period;
static bool use_sstc;
static struct { struct spinlock lock; struct timer *head; } timers;

void timer_init(void)
{
    char v[16];
    boot_time = rdtime();
    tick_hz = (u32)bootarg_u64("hz", 1000);
    if (tick_hz < 10 || tick_hz > 10000) tick_hz = 1000;
    period = machine.timebase / tick_hz;
    if (bootarg("tick", v, sizeof v))
        tick_mode = !strcmp(v, "periodic") ? TICK_PERIODIC : !strcmp(v, "idle") ? TICK_IDLE : TICK_FULL;
    /* Sstc arms the timer with one CSR write; without it (the U74) we ask the firmware. */
    use_sstc = machine.cpu[0].sstc && !(bootarg("timer", v, sizeof v) && !strcmp(v, "sbi"));
    spin_init(&timers.lock, "timers");
}

static void arm(u64 when)
{
    if (use_sstc) csr_write(0x14d, when);       /* stimecmp */
    else sbi_set_timer(when);
}

u64 jiffies(void) { return (rdtime() - boot_time) / period; }

static bool tick_wanted(struct cpu *c)          /* holds c->rq.lock */
{
    if (tick_mode == TICK_PERIODIC) return true;
    if (!c->proc) return false;
    return !(tick_mode == TICK_FULL && c->isolated && c->rq.nr == 0);
}

/* Decide when this hart next needs interrupting: its next tick if it has one, the
 * earliest sleeper if it is hart 0, otherwise never. Interrupts must be off.
 *
 * tick_on changes only under the run-queue lock. A waker adds a thread under the same
 * lock and then looks at tick_on, so either we see the thread here and keep ticking,
 * or it sees the tick stopped and sends an IPI that brings us back. */
void timer_update(void)
{
    struct cpu *c = mycpu();
    u64 when = INF_TIME;

    spin_lock(&c->rq.lock);
    bool want = tick_wanted(c);
    if (want && !c->tick_on) c->next_tick = rdtime() + period;
    c->tick_on = want;
    spin_unlock(&c->rq.lock);

    if (want) when = c->next_tick;
    if (c->id == 0) { u64 t = timer_next(); if (t < when) when = t; }
    if (when != c->armed) { c->armed = when; arm(when); }
}

static void wake_expired(u64 now)
{
    for (;;) {
        spin_lock(&timers.lock);
        struct timer *t = timers.head;
        if (!t || t->when > now) { spin_unlock(&timers.lock); return; }
        timers.head = t->next;
        t->queued = false;
        struct proc *p = t->p;
        spin_unlock(&timers.lock);
        proc_wake(p);                           /* takes p->lock, which sleepers hold first */
    }
}

void timer_intr(void)
{
    struct cpu *c = mycpu();
    u64 now = rdtime();
    if (c->tick_on && now >= c->next_tick) {
        c->st.ticks++;
        c->next_tick += period;
        if (c->next_tick <= now) c->next_tick = now + period;   /* fell behind: skip, don't burst */
        sched_tick();
    }
    if (c->id == 0) wake_expired(now);
    c->armed = 0;                               /* the interrupt stays pending until re-armed */
    timer_update();
}

u64 timer_next(void)
{
    spin_lock(&timers.lock);
    u64 t = timers.head ? timers.head->when : INF_TIME;
    spin_unlock(&timers.lock);
    return t;
}

void timer_add(struct timer *t)
{
    spin_lock(&timers.lock);
    struct timer **pp = &timers.head;
    while (*pp && (*pp)->when <= t->when) pp = &(*pp)->next;
    t->next = *pp;
    *pp = t;
    t->queued = true;
    bool first = timers.head == t;
    spin_unlock(&timers.lock);
    if (!first) return;
    if (mycpu()->id == 0) timer_update();
    else ipi_send(0, IPI_TIMER);                /* hart 0 may be asleep past this deadline */
}

void timer_del(struct timer *t)
{
    spin_lock(&timers.lock);
    for (struct timer **pp = &timers.head; t->queued && *pp; pp = &(*pp)->next)
        if (*pp == t) { *pp = t->next; t->queued = false; break; }
    spin_unlock(&timers.lock);
}
