/* The kernel's spinlock, nestable interrupt disabling, and the lock-order checker. */
#include "kernel.h"
#include "zj/locks.h"

#ifdef DEBUG
/* ---------- lock-order checker ----------
 * Locks with the same name are one class. Taking B while holding A records the edge
 * A -> B. If A is already reachable from B, some other path takes them the other way
 * round, and one day the two will meet: panic now, not then. */
#define MAX_CLASS 64
static const char *class_name[MAX_CLASS];       /* class 0 means untracked */
static u64 after[MAX_CLASS];                    /* after[a] bit b: b was taken under a */
static int nclass = 1;
static struct zj_spin graph_lock;
static bool expecting;
static int violations;

static u16 class_of(const char *name)
{
    push_off();
    zj_spin_lock(&graph_lock);
    int i = 1;
    while (i < nclass && strcmp(class_name[i], name)) i++;
    if (i == nclass) {
        if (nclass == MAX_CLASS) i = 0;
        else class_name[nclass++] = name;
    }
    zj_spin_unlock(&graph_lock);
    pop_off();
    return (u16)i;
}

static bool reachable(int from, int to)
{
    u64 seen = 1UL << from, frontier = seen;
    while (frontier) {
        int i = __builtin_ctzl(frontier);
        frontier &= frontier - 1;
        if (after[i] & (1UL << to)) return true;
        frontier |= after[i] & ~seen;
        seen |= after[i];
    }
    return false;
}

static void order_check(struct cpu *c, struct spinlock *l)
{
    if (!l->class) return;
    for (int i = 0; i < c->nheld; i++) {
        int h = c->held[i]->class;
        if (!h || (READ_ONCE(after[h]) & (1UL << l->class))) continue;
        zj_spin_lock(&graph_lock);
        bool bad = h == l->class || reachable(l->class, h);
        if (!bad) after[h] |= 1UL << l->class;
        zj_spin_unlock(&graph_lock);
        if (bad && expecting) { violations++; continue; }
        if (bad) panic("lock order: \"%s\" taken while holding \"%s\", but elsewhere \"%s\" comes first",
                       l->name, c->held[i]->name, l->name);
    }
}
static void held_push(struct cpu *c, struct spinlock *l)
{
    if (c->nheld == MAX_HELD) panic("too many spinlocks held");
    c->held[c->nheld++] = l;
}
static void held_pop(struct cpu *c, struct spinlock *l)
{
    for (int i = c->nheld - 1; i >= 0; i--)
        if (c->held[i] == l) {
            for (c->nheld--; i < c->nheld; i++) c->held[i] = c->held[i + 1];
            return;
        }
}
int lockdep_expect_violation(void (*fn)(void))
{
    violations = 0; expecting = true; fn(); expecting = false;
    return violations;
}
#else
static u16 class_of(const char *n) { (void)n; return 0; }
static void order_check(struct cpu *c, struct spinlock *l) { (void)c; (void)l; }
static void held_push(struct cpu *c, struct spinlock *l) { (void)c; (void)l; }
static void held_pop(struct cpu *c, struct spinlock *l) { (void)c; (void)l; }
int lockdep_expect_violation(void (*fn)(void)) { (void)fn; return -1; }
#endif

void spin_init(struct spinlock *l, const char *name)
{
    *l = (struct spinlock){ .name = name, .class = class_of(name) };
}

/* Interrupts stay off while any spinlock is held: a handler that wanted the same
 * lock would otherwise spin forever against the code it interrupted. */
void push_off(void)
{
    bool on = intr_get();
    intr_off();
    struct cpu *c = mycpu();
    if (c->noff++ == 0) c->intena = on;
}

void pop_off(void)
{
    struct cpu *c = mycpu();
    if (intr_get()) panic("pop_off: interrupts on");
    if (c->noff < 1) panic("pop_off: not nested");
    if (--c->noff == 0 && c->intena) intr_on();
}

bool spin_held(struct spinlock *l) { return READ_ONCE(l->locked) && READ_ONCE(l->owner) == mycpu(); }

void spin_lock(struct spinlock *l)
{
    push_off();
    struct cpu *c = mycpu();
    if (spin_held(l)) panic("spinlock \"%s\" taken twice", l->name);
    order_check(c, l);
    while (zj_swap_acquire(&l->locked, 1))
        while (READ_ONCE(l->locked)) { cpu_relax(); halt_if_panicked(); }
    WRITE_ONCE(l->owner, c);
    held_push(c, l);
}

void spin_unlock(struct spinlock *l)
{
    if (!spin_held(l)) panic("spinlock \"%s\" released by a non-owner", l->name);
    held_pop(mycpu(), l);
    WRITE_ONCE(l->owner, NULL);
    zj_swap_release0(&l->locked);
    pop_off();
}
