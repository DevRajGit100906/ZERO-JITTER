/* Processes and threads: creation, exec, exit, wait, kill and timed sleep.
 *
 * Lock order: tree_lock -> childq -> p->lock. tree_lock guards slot allocation and the
 * parent links; p->lock guards p->state. */
#include "kernel.h"

void fp_save(u64 *);

struct proc procs[NPROC];
static struct spinlock tree_lock;
static int next_pid = 1;
static struct proc *initproc;                   /* adopts orphans */

void proc_init(void)
{
    spin_init(&tree_lock, "proctree");
    for (int i = 0; i < NPROC; i++) {
        spin_init(&procs[i].lock, "proc");
        wq_init(&procs[i].childq, "childq");
        procs[i].kstack = KSTACK_BASE + (u64)i * KSTACK_SLOT + KSTACK_SIZE;
    }
}

struct proc *myproc(void)
{
    push_off();
    struct proc *p = mycpu()->proc;
    pop_off();
    return p;
}

/* ---------- birth ---------- */

/* First code a new thread runs, entered from the scheduler holding p->lock. */
static void thread_start(void)
{
    struct proc *p = mycpu()->proc;
    spin_unlock(&p->lock);
    if (p->kthread) {
        intr_on();
        p->kfn(p->karg);
        proc_exit(0);
    }
    intr_off();
    p->last = rdtime();
    enter_user(p->tf);
}

static struct proc *alloc_proc(const char *name)
{
    spin_lock(&tree_lock);
    struct proc *p = NULL;
    for (int i = 0; i < NPROC && !p; i++) if (procs[i].state == UNUSED) p = &procs[i];
    if (!p) { spin_unlock(&tree_lock); return NULL; }
    p->state = EMBRYO;
    p->pid = p->tgid = next_pid++;
    p->parent = initproc;
    spin_unlock(&tree_lock);

    p->killed = p->kthread = p->fp_live = p->onrq = false;
    p->kill_cause = p->xstatus = 0;
    p->mm = NULL; p->tf = NULL; p->wq = NULL;
    p->timer = (struct timer){ .p = p };
    memset(p->ofile, 0, sizeof p->ofile);
    memset(p->fp, 0, sizeof p->fp);
    strlcpy(p->name, name, sizeof p->name);
    p->affinity = ~isolated_mask;
    p->cpu = 0;
    p->level = 0; p->allot = p->epoch = p->pass = p->slice = 0;
    p->tickets = 100;
    p->utime = p->stime = p->nswitch = p->offcpu = 0;
    p->created = rdtime();
    p->first_run = p->finished = 0;
    p->ctx = (struct context){ .ra = (u64)thread_start, .sp = p->kstack + KSTACK_SIZE };
    return p;
}

static void free_proc(struct proc *p) { p->parent = NULL; __atomic_store_n(&p->state, UNUSED, __ATOMIC_RELEASE); }

static void make_user(struct proc *p)           /* the trap frame sits at the top of the stack */
{
    p->tf = (struct trapframe *)(p->kstack + KSTACK_SIZE - TF_SIZE);
    memset(p->tf, 0, sizeof *p->tf);
    p->tf->sstatus = (csr_read(sstatus) & ~(SR_SPP | SR_SIE | SR_SUM | SR_FS)) | SR_SPIE | SR_FS_INITIAL;
    p->fp_live = true;
    p->ctx.sp = (u64)p->tf;
}

static void start(struct proc *p)
{
    spin_lock(&p->lock);
    p->state = RUNNABLE;
    sched_enqueue(p, true);
    spin_unlock(&p->lock);
}

struct proc *kthread_create(void (*fn)(void *), void *arg, const char *name, u32 affinity)
{
    struct proc *p = alloc_proc(name);
    if (!p) panic("no thread slot for %s", name);
    p->kthread = true;
    p->kfn = fn; p->karg = arg;
    if (affinity) p->affinity = affinity;
    if (!initproc) initproc = p;
    start(p);
    return p;
}

/* ---------- exec ---------- */

/* Build a fresh address space holding the program and its arguments. */
static struct mm *load_program(const char *path, char *const argv[], u64 *entry, u64 *sp, u64 *uargv, int *err)
{
    u64 size; int order = 0;
    void *file = fs_mounted() ? fs_slurp(path, &size, &order) : NULL;
    const u8 *img = file ? file : initfs_find(path, &size);
    if (!img) { *err = -ZJ_ENOENT; return NULL; }
    struct mm *mm = mm_create();
    *err = mm ? elf_load(mm, img, size, entry) : -ZJ_ENOMEM;
    if (file) page_free(file, order);

    /* Below the stack's VMA is nothing at all, which is its guard page. */
    const u64 stack = 256 * 1024;
    if (!*err) *err = mm_add_vma(mm, USER_TOP - stack, USER_TOP, PTE_R | PTE_W, 0);
    if (!*err) *err = mm_populate(mm, USER_TOP - PGSIZE, USER_TOP);
    if (*err) { if (mm) mm_put(mm); return NULL; }

    /* Arguments go in the top page, written through the direct map: strings, then argv[]. */
    int l = 0, argc = 0;
    u8 *top = pa2va(PTE_PA(*vm_walk(mm->root, USER_TOP - PGSIZE, &l, false)));
    u64 off = PGSIZE, uptr[MAXARG + 1];
    for (; argv && argv[argc] && argc < MAXARG; argc++) {
        size_t n = strlen(argv[argc]) + 1;
        if (n + 512 > off) { *err = -ZJ_EINVAL; mm_put(mm); return NULL; }
        off -= n;
        memcpy(top + off, argv[argc], n);
        uptr[argc] = USER_TOP - PGSIZE + off;
    }
    uptr[argc] = 0;
    off = ALIGN_DOWN(off - (u64)(argc + 1) * 8, 16);
    memcpy(top + off, uptr, (size_t)(argc + 1) * 8);
    *sp = *uargv = USER_TOP - PGSIZE + off;
    *err = argc;
    return mm;
}

static void set_regs(struct proc *p, u64 entry, u64 sp, int argc, u64 argv)
{
    u64 st = p->tf->sstatus;
    memset(p->tf, 0, sizeof *p->tf);
    p->tf->sstatus = (st & ~SR_FS) | SR_FS_INITIAL;
    p->tf->sepc = entry; p->tf->x[2] = sp; p->tf->x[10] = (u64)argc; p->tf->x[11] = argv;
}

static const char *basename(const char *s) { const char *b = s; for (; *s; s++) if (*s == '/') b = s + 1; return b; }

int proc_exec(const char *path, char *const argv[])
{
    struct proc *p = myproc();
    if (READ_ONCE(p->mm->ref) > 1) return -ZJ_EBUSY;    /* sibling threads are using it */
    u64 entry, sp, uargv; int argc;
    struct mm *mm = load_program(path, argv, &entry, &sp, &uargv, &argc);
    if (!mm) return argc;

    push_off();                                 /* p->mm and satp must change together */
    struct mm *old = p->mm;
    mm_deactivate(old);
    p->mm = mm;
    mm_activate(mm);
    pop_off();
    mm_put(old);
    strlcpy(p->name, basename(path), sizeof p->name);
    set_regs(p, entry, sp, argc, uargv);
    return argc;                                /* becomes a0: main's first argument */
}

int proc_spawn(const char *path, char *const argv[])
{
    u64 entry, sp, uargv; int argc;
    struct mm *mm = load_program(path, argv, &entry, &sp, &uargv, &argc);
    if (!mm) return argc;
    struct proc *p = alloc_proc(basename(path));
    if (!p) { mm_put(mm); return -ZJ_ENOMEM; }
    p->mm = mm;
    p->parent = myproc();
    make_user(p);
    set_regs(p, entry, sp, argc, uargv);
    int pid = p->pid;
    start(p);
    return pid;
}

/* ---------- fork and threads ---------- */
static struct proc *clone_common(struct proc *p)
{
    struct proc *n = alloc_proc(p->name);
    if (!n) return NULL;
    make_user(n);
    *n->tf = *p->tf;
    n->parent = p;
    n->affinity = p->affinity;
    n->tickets = p->tickets;
    for (int i = 0; i < NOFILE; i++) if (p->ofile[i]) n->ofile[i] = file_dup(p->ofile[i]);
    return n;
}

int proc_fork(void)
{
    struct proc *p = myproc();
    if (p->mm->pinned) return -ZJ_EPERM;
    struct mm *mm = mm_fork(p->mm);
    if (!mm) return -ZJ_ENOMEM;
    struct proc *n = clone_common(p);
    if (!n) { mm_put(mm); return -ZJ_ENOMEM; }
    n->mm = mm;
    push_off();
    fp_save(p->fp);                             /* the live copy is in this hart's registers */
    pop_off();
    memcpy(n->fp, p->fp, sizeof n->fp);
    n->tf->x[10] = 0;                           /* fork returns twice */
    int pid = n->pid;
    start(n);
    return pid;
}

/* A thread is a process that shares its creator's address space. */
int proc_thread(u64 entry, u64 a0, u64 a1, u64 sp)
{
    struct proc *p = myproc(), *n = clone_common(p);
    if (!n) return -ZJ_ENOMEM;
    n->tgid = p->tgid;
    n->mm = p->mm;
    mm_get(n->mm);
    n->tf->sepc = entry; n->tf->x[2] = ALIGN_DOWN(sp, 16);
    n->tf->x[10] = a0; n->tf->x[11] = a1; n->tf->x[1] = 0;
    int pid = n->pid;
    start(n);
    return pid;
}

/* ---------- death ---------- */

/* Wake a sleeper that is waiting for time rather than for a wait queue. */
void proc_wake(struct proc *p)
{
    spin_lock(&p->lock);
    if (p->state == SLEEPING && !p->wq) { p->state = RUNNABLE; sched_enqueue(p, true); }
    spin_unlock(&p->lock);
}

static void kill_one(struct proc *p)
{
    WRITE_ONCE(p->killed, true);
    spin_lock(&p->lock);
    struct waitq *q = p->wq;
    enum pstate st = p->state;
    int cpu = p->cpu;
    spin_unlock(&p->lock);
    if (st == RUNNING && cpu != mycpu()->id) ipi_send(cpu, IPI_RESCHED);    /* it may never trap by itself */
    if (st != SLEEPING) return;
    if (!q) { proc_wake(p); return; }
    spin_lock(&q->lock);                        /* queue first, then proc: the waker's order */
    spin_lock(&p->lock);
    if (p->wq == q) {
        list_del(&p->wqn);
        p->wq = NULL;
        p->state = RUNNABLE;
        sched_enqueue(p, true);
    }
    spin_unlock(&p->lock);
    spin_unlock(&q->lock);
}

/* Kill by pid, or every other thread of a group. tree_lock keeps the slots from being
 * freed and reused between finding a victim and killing it. */
static int kill_matching(int pid, int tgid, struct proc *except)
{
    int n = 0;
    spin_lock(&tree_lock);
    for (int i = 0; i < NPROC; i++) {
        struct proc *q = &procs[i];
        if (q == except || q->kthread || q->state <= EMBRYO || q->state == ZOMBIE) continue;
        if (q->pid == pid || q->tgid == tgid) { kill_one(q); n++; }
    }
    spin_unlock(&tree_lock);
    return n;
}
int proc_kill(int pid) { return kill_matching(pid, 0, NULL) ? 0 : -ZJ_ENOENT; }

void proc_exit(int status)
{
    struct proc *p = myproc();
    if (p->mm && (p->tgid == p->pid || (status & ZJ_STATUS_KILLED)))
        kill_matching(0, p->tgid, p);           /* the first thread, or a crash, ends the process */
    for (int i = 0; i < NOFILE; i++) if (p->ofile[i]) { file_close(p->ofile[i]); p->ofile[i] = NULL; }
    if (p->mm) {
        push_off();
        struct mm *mm = p->mm;
        p->mm = NULL;
        mm_deactivate(mm);
        pop_off();
        mm_put(mm);
    }

    spin_lock(&tree_lock);
    bool orphans = false;
    for (int i = 0; i < NPROC; i++)
        if (procs[i].parent == p) { procs[i].parent = initproc; orphans = true; }
    if (orphans) wq_wake(&initproc->childq, WAKE_ALL);
    if (p->parent) wq_wake(&p->parent->childq, WAKE_ALL);
    spin_lock(&p->lock);                        /* held into the scheduler: wait() cannot free */
    p->xstatus = status;                        /* this slot while we still stand on its stack */
    p->finished = rdtime();
    p->fp_live = false;
    p->tf = NULL;
    p->state = ZOMBIE;
    spin_unlock(&tree_lock);
    sched();
    panic("a zombie ran");
}

int proc_wait(int *status, struct zj_procstat *st)
{
    struct proc *p = myproc();
    spin_lock(&tree_lock);
    for (;;) {
        bool any = false;
        for (int i = 0; i < NPROC; i++) {
            struct proc *c = &procs[i];
            if (c->parent != p || c->state == UNUSED) continue;
            any = true;
            spin_lock(&c->lock);
            if (c->state == ZOMBIE) {
                int pid = c->pid;
                if (status) *status = c->xstatus;
                if (st) *st = (struct zj_procstat){ .created = c->created, .first_run = c->first_run,
                    .finished = c->finished, .utime = c->utime, .stime = c->stime, .switches = c->nswitch,
                    .pid = pid, .status = c->xstatus };
                free_proc(c);
                spin_unlock(&c->lock);
                spin_unlock(&tree_lock);
                return pid;
            }
            spin_unlock(&c->lock);
        }
        if (!any || (p->killed && !p->kthread)) { spin_unlock(&tree_lock); return -ZJ_ECHILD; }
        wq_sleep(&p->childq, &tree_lock);
    }
}

/* ---------- time, affinity, listing ---------- */
void proc_sleep_until(u64 when)
{
    struct proc *p = myproc();
    spin_lock(&p->lock);
    while (rdtime() < when && !p->killed) {
        p->timer.when = when;
        p->state = SLEEPING;                    /* before timer_add: it can fire at once, but */
        timer_add(&p->timer);                   /* proc_wake needs p->lock, so not until sched() */
        sched();
        timer_del(&p->timer);
    }
    spin_unlock(&p->lock);
}
void sleep_ms(u64 ms) { proc_sleep_until(rdtime() + ms_to_time(ms)); }

/* Pin the caller. Returns on one of the harts asked for; from then on the load balancer
 * has no say. Naming an isolated hart here is the only way onto it. */
int proc_affinity(u32 mask)
{
    struct proc *p = myproc();
    if (!(mask & online_mask)) return -ZJ_EINVAL;
    spin_lock(&p->lock);
    p->affinity = mask;
    if (!(mask >> mycpu()->id & 1)) { p->state = RUNNABLE; sched(); }
    spin_unlock(&p->lock);
    return 0;
}

int proc_info(int idx, struct zj_psinfo *o)
{
    if (idx < 0 || idx >= NPROC) return -ZJ_EINVAL;
    struct proc *p = &procs[idx];
    if (p->state == UNUSED) return 0;
    struct proc *par = p->parent;
    *o = (struct zj_psinfo){ .pid = p->pid, .ppid = par ? par->pid : 0, .state = p->state, .cpu = p->cpu,
                             .utime = p->utime, .stime = p->stime, .switches = p->nswitch };
    strlcpy(o->name, p->name, sizeof o->name);
    return 1;
}

void proc_list(void)
{
    static const char *const st[] = { "unused", "embryo", "ready", "running", "sleeping", "zombie" };
    struct zj_psinfo i;
    kprintf("\n  pid  ppid cpu state     utime(us)   stime(us) name\n");
    for (int n = 0; n < NPROC; n++)
        if (proc_info(n, &i) == 1)
            kprintf("%5d %5d %3d %-8s %10lu  %10lu %s\n", i.pid, i.ppid, i.cpu, st[i.state],
                    time_to_us(i.utime), time_to_us(i.stime), i.name);
}
