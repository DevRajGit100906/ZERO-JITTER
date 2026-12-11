/* In-kernel tests, run at boot with `selftest`. Anything a user program can test is in
 * user/tests/usertests.c instead; what is here needs to be inside. */
#include "kernel.h"
#include "zj/locks.h"

static int failures;
#define CHECK(c) do { if (!(c)) { failures++; kprintf("    FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static u64 rng = 88172645463325252UL;
static u32 rnd(u32 n) { rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17; return (u32)(rng >> 16) % n; }

/* Run fn(arg[i]) on a thread pinned to each online cpu, and wait for all of them. */
static struct semaphore done;
static void (*job)(int);
static void job_thread(void *arg) { job((int)(u64)arg); sem_post(&done); }
static int on_all_cpus(void (*fn)(int))
{
    int n = 0;
    job = fn;
    sem_init(&done, "test.done", 0);
    for (int i = 0; i < machine.ncpu; i++)
        if (online_mask >> i & 1) { kthread_create(job_thread, (void *)(u64)i, "job", 1u << i); n++; }
    for (int i = 0; i < n; i++) sem_wait(&done);
    return n;
}

/* ---------- phase 0 and 1 ---------- */
static void t_format(void)
{
    char b[64];
    ksnprintf(b, sizeof b, "%d|%5u|%-4d|%04x|%s|%c|%%", -42, 7u, 3, 0xabu, "hi", 'z');
    CHECK(!strcmp(b, "-42|    7|3   |00ab|hi|z|%"));
    CHECK(crc32c(0, "123456789", 9) == 0xE3069283);             /* the standard check value */
    CHECK(strtou("0x1f", NULL) == 31);
}

static void do_illegal(void) { __asm__ volatile(".4byte 0xffffffff"); }
static void do_ebreak(void)  { __asm__ volatile("ebreak"); }
static void do_load(void)    { (void)*(volatile u64 *)0x1000; }
static void do_store(void)   { *(volatile u64 *)(KSTACK_BASE) = 1; }            /* a guard page */
static void do_wtext(void)   { *(volatile u32 *)(u64)&do_illegal = 0; }
static void do_wtext2(void)  { *(volatile u32 *)((u64)&do_illegal - kernel_pa_offset + DIRECT_BASE) = 0; }
static void do_jump(void)    { ((void (*)(void))&rng)(); }                      /* data is not code */
static void do_nothing(void) { }
static void t_exceptions(void)
{
    u64 va;
    CHECK(trap_probe(do_illegal, NULL) == EXC_INSN_ILLEGAL);
    CHECK(trap_probe(do_ebreak, NULL) == EXC_BREAKPOINT);
    CHECK(trap_probe(do_load, &va) == EXC_LOAD_PF && va == 0x1000);
    CHECK(trap_probe(do_store, &va) == EXC_STORE_PF && va == KSTACK_BASE);
    CHECK(trap_probe(do_wtext, NULL) == EXC_STORE_PF);
    CHECK(trap_probe(do_wtext2, NULL) == EXC_STORE_PF);         /* nor through the direct map */
    CHECK(trap_probe(do_jump, &va) == EXC_INSN_PF && va == (u64)&rng);
    CHECK(trap_probe(do_nothing, NULL) == ~0UL);
}

/* ---------- phase 2 ---------- */
static void t_buddy(void)
{
    enum { N = 200 };
    static struct { u64 *p; int order; } a[N];
    u64 before[MAX_ORDER + 1], after[MAX_ORDER + 1], free0 = pages_free();
    buddy_stats(before);
    for (int i = 0; i < 5000; i++) {
        int k = (int)rnd(N);
        if (a[k].p) {
            CHECK(a[k].p[0] == (u64)k && a[k].p[(512UL << a[k].order) - 1] == (u64)k);
            page_free(a[k].p, a[k].order);
            a[k].p = NULL;
        } else {
            a[k].order = (int)rnd(6);
            a[k].p = page_alloc(a[k].order);
            if (!a[k].p) continue;
            CHECK(((u64)a[k].p & (((u64)PGSIZE << a[k].order) - 1)) == 0);      /* naturally aligned */
            a[k].p[0] = a[k].p[(512UL << a[k].order) - 1] = (u64)k;
        }
    }
    for (int k = 0; k < N; k++) if (a[k].p) { page_free(a[k].p, a[k].order); a[k].p = NULL; }
    buddy_stats(after);
    CHECK(pages_free() == free0);
    CHECK(after[MAX_ORDER] == before[MAX_ORDER]);               /* everything merged back */
}

static void t_kmalloc(void)
{
    enum { N = 400 };
    static struct { u8 *p; u32 n; } a[N];
    u64 live0, slab0, live, slab, worst = 0;
    kmalloc_stats(&live0, &slab0);
    for (int i = 0; i < 20000; i++) {
        int k = (int)rnd(N);
        if (a[k].p) {
            CHECK(a[k].p[0] == (u8)k && a[k].p[a[k].n - 1] == (u8)k);
            kfree(a[k].p);
            a[k].p = NULL;
        } else {
            a[k].n = 2 + rnd(rnd(8) ? 200 : 3000);
            a[k].p = kmalloc(a[k].n);
            CHECK(a[k].p != NULL);
            a[k].p[0] = a[k].p[a[k].n - 1] = (u8)k;
        }
        kmalloc_stats(&live, &slab);
        if (slab > live && slab - live > worst) worst = slab - live;
    }
    kmalloc_stats(&live, &slab);
    kprintf("    heap after 20000 operations: %lu bytes live in %lu of slabs (%lu%% idle), worst idle %lu\n",
            live, slab, slab ? (slab - live) * 100 / slab : 0, worst);
    for (int k = 0; k < N; k++) { kfree(a[k].p); a[k].p = NULL; }
    kmalloc_stats(&live, &slab);
    CHECK(live == live0);
}

static void t_vm(void)
{
    CHECK(kvm_count_wx() == 0);
    struct mm *mm = mm_create();
    CHECK(mm_add_vma(mm, USER_MMAP, USER_MMAP + MEGAPAGE, PTE_R | PTE_W, VMA_HUGE) == 0);
    CHECK(mm_add_vma(mm, USER_MMAP + 0x1000, USER_MMAP + 0x2000, PTE_R, 0) == -ZJ_EEXIST);
    CHECK(mm_add_vma(mm, 0x20000, 0x24000, PTE_R | PTE_W, 0) == 0);
    u64 free0 = pages_free();
    CHECK(mm_populate(mm, USER_MMAP, USER_MMAP + MEGAPAGE) == 0);
    CHECK(mm_populate(mm, 0x20000, 0x24000) == 0);
    int l = 0;
    pte_t *pte = vm_walk(mm->root, USER_MMAP + 0x12345, &l, false);
    CHECK(pte && l == 1 && (*pte & (PTE_V | PTE_U | PTE_W)) == (PTE_V | PTE_U | PTE_W));    /* one 2 MiB leaf */
    l = 0;
    pte = vm_walk(mm->root, 0x21000, &l, false);
    CHECK(pte && l == 0 && (*pte & PTE_V) && !(*pte & PTE_G));
    CHECK(vm_fault(mm, 0x30000, EXC_LOAD_PF) != 0);             /* outside every region */
    CHECK(vm_fault(mm, 0x20000, EXC_INSN_PF) != 0);             /* data is not executable */

    struct mm *kid = mm_fork(mm);                               /* copy-on-write, without a process */
    CHECK(kid != NULL);
    l = 0; pte = vm_walk(mm->root, 0x21000, &l, false);
    CHECK((*pte & PTE_COW) && !(*pte & PTE_W));
    u64 shared = PTE_PA(*pte);
    CHECK(vm_fault(kid, 0x21000, EXC_STORE_PF) == 0);           /* the first writer copies */
    l = 0; CHECK(PTE_PA(*vm_walk(kid->root, 0x21000, &l, false)) != shared);
    CHECK(vm_fault(mm, 0x21000, EXC_STORE_PF) == 0);            /* the last owner just takes it back */
    CHECK(PTE_PA(*pte) == shared && (*pte & PTE_W) && !(*pte & PTE_COW));
    mm_put(kid);

    CHECK(mm_unmap(mm, USER_MMAP, MEGAPAGE) == 0);
    CHECK(mm_pin(mm, 0, 0) == 0);
    CHECK(mm_unmap(mm, 0x20000, 0x4000) == -ZJ_EPERM);          /* pinned: no unmap, no shootdown */
    mm_put(mm);
    CHECK(pages_free() >= free0);
}

static void t_pager(void)
{
    static const u16 belady[] = { 1, 2, 3, 4, 1, 2, 5, 1, 2, 3, 4, 5 };
    static u64 lat[1500]; static u16 refs[1500];
    u64 h1, h2;
    CHECK(pager_run(PAGER_FIFO, belady, 12, 8, 3, lat, NULL) == 9);     /* Belady's anomaly: */
    CHECK(pager_run(PAGER_FIFO, belady, 12, 8, 4, lat, NULL) == 10);    /* more frames, more faults */
    for (int i = 0; i < 1500; i++) refs[i] = (u16)((rnd(5) ? rnd(8) : rnd(40)) | (rnd(4) ? 0 : 0x8000));
    u64 fifo = pager_run(PAGER_FIFO, refs, 1500, 40, 16, lat, NULL);
    u64 clock = pager_run(PAGER_CLOCK, refs, 1500, 40, 16, lat, &h1);
    u64 second = pager_run(PAGER_SECOND, refs, 1500, 40, 16, lat, &h2);
    kprintf("    faults on a skewed string: fifo %lu, clock %lu, second chance %lu\n", fifo, clock, second);
    CHECK(clock == second && h1 == h2);         /* the same policy in two shapes: identical evictions */
    CHECK(clock < fifo);                        /* and noticing use is worth something */
}

/* ---------- phase 4: timers ---------- */
static int order[4]; static int norder;
static void sleeper(void *arg)
{
    u64 ms = (u64)arg, t = rdtime();
    sleep_ms(ms);
    t = rdtime() - t;
    CHECK(t >= ms_to_time(ms));
    order[__atomic_fetch_add(&norder, 1, __ATOMIC_SEQ_CST)] = (int)ms;
    sem_post(&done);
}
static void t_timers(void)
{
    static const u64 ms[] = { 120, 30, 210, 75 };
    sem_init(&done, "test.done", 0);
    norder = 0;
    for (int i = 0; i < 4; i++) kthread_create(sleeper, (void *)ms[i], "sleeper", 0);
    for (int i = 0; i < 4; i++) sem_wait(&done);
    CHECK(order[0] == 30 && order[1] == 75 && order[2] == 120 && order[3] == 210);
    u64 j = jiffies();
    sleep_ms(100);
    CHECK(jiffies() - j >= tick_hz / 10);
}

/* ---------- phase 5 ---------- */
enum { ITER = 20000 };
static struct zj_spin ls; static struct zj_ticket lt; static struct zj_mcs lm; static struct spinlock lk;
static struct zj_mcs_node mcs_node[NCPU];
static volatile u64 counter[4];
static void hammer(int cpu)
{
    for (int i = 0; i < ITER; i++) {
        push_off(); zj_spin_lock(&ls); counter[0]++; zj_spin_unlock(&ls); pop_off();
        push_off(); zj_ticket_lock(&lt); counter[1]++; zj_ticket_unlock(&lt); pop_off();
        push_off(); zj_mcs_lock(&lm, &mcs_node[cpu]); counter[2]++; zj_mcs_unlock(&lm, &mcs_node[cpu]); pop_off();
        spin_lock(&lk); counter[3]++; spin_unlock(&lk);
    }
}
static void t_locks(void)
{
    spin_init(&lk, "test.lock");
    for (int i = 0; i < 4; i++) counter[i] = 0;
    u64 n = (u64)on_all_cpus(hammer) * ITER;
    for (int i = 0; i < 4; i++) CHECK(counter[i] == n);
}

static struct spinlock la, lb;
static void ab_then_ba(void)
{
    spin_lock(&la); spin_lock(&lb); spin_unlock(&lb); spin_unlock(&la);
    spin_lock(&lb); spin_lock(&la); spin_unlock(&la); spin_unlock(&lb);
}
static void t_lockdep(void)
{
    spin_init(&la, "test.a"); spin_init(&lb, "test.b");
    int v = lockdep_expect_violation(ab_then_ba);               /* never deadlocks here, could elsewhere */
    CHECK(v == 1 || v == -1);
    if (v < 0) kprintf("    (release build: the lock-order checker is compiled out)\n");
}

/* A bounded buffer twice (OSTEP 30 and 31). Consumers add up what they take; the total
 * only comes out right if every item is taken exactly once. */
enum { SLOTS = 8, PRODUCERS = 4, CONSUMERS = 3, ITEMS = 6000 };
static u32 ring[SLOTS]; static u32 head, tail, produced, consumed; static u64 total;
static struct spinlock bl; static struct condvar not_full, not_empty;
static struct semaphore empty_slots, full_slots;

static void cv_producer(void *a)
{
    (void)a;
    for (;;) {
        spin_lock(&bl);
        while (head - tail == SLOTS) cond_wait(&not_full, &bl);
        bool more = produced < ITEMS;
        if (more) { ring[head++ % SLOTS] = ++produced; cond_signal(&not_empty); }
        spin_unlock(&bl);
        if (!more) break;
    }
    sem_post(&done);
}
static void cv_consumer(void *a)
{
    (void)a;
    for (;;) {
        spin_lock(&bl);
        while (head == tail && consumed < ITEMS) cond_wait(&not_empty, &bl);
        bool more = consumed < ITEMS;
        if (more) {
            total += ring[tail++ % SLOTS];
            if (++consumed == ITEMS) cond_broadcast(&not_empty);        /* nobody else is coming */
            cond_signal(&not_full);
        }
        spin_unlock(&bl);
        if (!more) break;
    }
    sem_post(&done);
}
static void sem_producer(void *a)
{
    u32 quota = (u32)(u64)a;
    for (u32 i = 0; i < quota; i++) {
        sem_wait(&empty_slots);
        spin_lock(&bl); ring[head++ % SLOTS] = ++produced; spin_unlock(&bl);
        sem_post(&full_slots);
    }
    sem_post(&done);
}
static void sem_consumer(void *a)
{
    u32 quota = (u32)(u64)a;
    for (u32 i = 0; i < quota; i++) {
        sem_wait(&full_slots);
        spin_lock(&bl); total += ring[tail++ % SLOTS]; spin_unlock(&bl);
        sem_post(&empty_slots);
    }
    sem_post(&done);
}
static void t_bounded_buffer(void)
{
    const u64 want = (u64)ITEMS * (ITEMS + 1) / 2;
    spin_init(&bl, "test.ring");
    cond_init(&not_full, "test.notfull"); cond_init(&not_empty, "test.notempty");
    sem_init(&done, "test.done", 0);
    head = tail = produced = consumed = 0; total = 0;
    for (int i = 0; i < PRODUCERS; i++) kthread_create(cv_producer, NULL, "producer", 0);
    for (int i = 0; i < CONSUMERS; i++) kthread_create(cv_consumer, NULL, "consumer", 0);
    for (int i = 0; i < PRODUCERS + CONSUMERS; i++) sem_wait(&done);
    CHECK(total == want && head == tail);

    sem_init(&empty_slots, "test.sem", SLOTS); sem_init(&full_slots, "test.sem", 0);
    head = tail = produced = 0; total = 0;
    for (u64 i = 0; i < PRODUCERS; i++) kthread_create(sem_producer, (void *)(u64)(ITEMS / PRODUCERS), "producer", 0);
    for (u64 i = 0; i < CONSUMERS; i++) kthread_create(sem_consumer, (void *)(u64)(ITEMS / CONSUMERS), "consumer", 0);
    for (int i = 0; i < PRODUCERS + CONSUMERS; i++) sem_wait(&done);
    CHECK(total == want && head == tail);
}

static void t_shootdown(void)
{
    enum { N = 200 };
    static u64 local[N], remote[N];
    u64 others = 0;
    push_off();
    for (int i = 0; i < machine.ncpu; i++) if (&cpus[i] != mycpu() && cpus[i].online) others |= 1UL << cpus[i].hartid;
    for (int i = 0; i < N; i++) {
        u64 t = rdcycle(); sfence_va(USER_MMAP); local[i] = rdcycle() - t;
        t = rdcycle(); if (others) sbi_remote_sfence(others, USER_MMAP, PGSIZE); remote[i] = rdcycle() - t;
    }
    pop_off();
    isort(local, N); isort(remote, N);
    kprintf("    sfence.vma: local p50 %lu cycles; every other hart by SBI p50 %lu, p99 %lu\n", local[N / 2], remote[N / 2], remote[N * 99 / 100]);
}

/* ---------- phase 7 ---------- */
static void t_disk(void)
{
    if (!virtio_blk_sectors()) { kprintf("    (no disk attached, skipped)\n"); return; }
    u8 *a = page_zalloc(0), *b = page_zalloc(0);
    enum { N = 100 };
    static u64 lat[2][N];
    for (int polled = 0; polled < 2; polled++) {
        virtio_blk_set_polled(polled);
        for (int i = 0; i < N; i++) {
            u64 t = rdcycle();
            CHECK(virtio_blk_rw(0, polled ? b : a, 8, false) == 0);
            lat[polled][i] = rdcycle() - t;
        }
        isort(lat[polled], N);
    }
    virtio_blk_set_polled(false);
    CHECK(!memcmp(a, b, PGSIZE) && !memcmp(a, "ZJDISK1", 8));
    CHECK(virtio_blk_flush() == 0);
    CHECK(virtio_blk_rw(virtio_blk_sectors(), a, 1, false) < 0);        /* past the end */
    kprintf("    4 KiB read: interrupt p50 %lu cycles, polled p50 %lu\n", lat[0][N / 2], lat[1][N / 2]);
    page_free(a, 0); page_free(b, 0);
}

static void t_olog(void)
{
    struct zj_olog_info i0, i1;
    olog_info(&i0);
    if (!i0.capacity_bytes) { kprintf("    (no log partition, skipped)\n"); return; }
    static u8 payload[3000];
    for (u32 n = 0; n < 100; n++) {
        memset(payload, (int)n, sizeof payload);
        CHECK(olog_append(1, 0, payload, 1 + rnd(sizeof payload - 1)) == 0);
        if (n % 7 == 0) CHECK(olog_commit() == 0);
    }
    CHECK(olog_commit() == 0);
    olog_info(&i1);
    CHECK(i1.last_seq == i0.last_seq + 100);
    for (int n = 0; n < 200; n++) CHECK(olog_append(1, 0, payload, sizeof payload) == 0);  /* spills, no commit */
    olog_recover();                                                     /* as a reboot would */
    olog_info(&i1);
    CHECK(i1.last_seq == i0.last_seq + 100 && i1.discarded > 0);
    CHECK(olog_append(1, 0, payload, 10) == 0 && olog_commit() == 0);   /* and it can go on */
    olog_recover();
    olog_info(&i1);
    CHECK(i1.last_seq == i0.last_seq + 101 && i1.discarded == 0);
}

int selftest_run(void)
{
    static const struct { const char *name; void (*fn)(void); } tests[] = {
        { "printf and crc32c", t_format }, { "exceptions report their cause", t_exceptions },
        { "buddy allocator", t_buddy }, { "kmalloc", t_kmalloc }, { "address spaces and W^X", t_vm },
        { "page replacement", t_pager }, { "timers", t_timers }, { "spin, ticket and mcs locks", t_locks },
        { "lock-order checker", t_lockdep }, { "bounded buffer, twice", t_bounded_buffer },
        { "tlb shootdown cost", t_shootdown }, { "virtio-blk", t_disk }, { "order log recovery", t_olog },
    };
    proc_affinity(1);
    for (size_t i = 0; i < ARRAY_LEN(tests); i++) {
        int before = failures;
        kprintf("  %s\n", tests[i].name);
        tests[i].fn();
        kprintf("  %s %s\n", failures == before ? "PASS" : "FAIL", tests[i].name);
    }
    return failures;
}

/* ---------- dying on purpose ---------- */
static volatile int sink;
static __attribute__((noinline)) int recurse(int n)
{
    volatile char pad[256];
    pad[0] = (char)n;
    sink = pad[0];
    return sink < 1000 ? recurse(n + 1) + pad[0] : 0;           /* a char never gets there */
}

void selftest_crash(const char *what)
{
    kprintf("crash: %s\n", what);
    if (!strcmp(what, "stack")) recurse(0);
    if (!strcmp(what, "null")) *(volatile int *)0 = 1;
    if (!strcmp(what, "wx")) do_wtext();
    if (!strcmp(what, "lockorder")) { spin_init(&la, "test.a"); spin_init(&lb, "test.b"); ab_then_ba(); }
    kprintf("crash: survived\n");                          /* e.g. lockorder in a release build */
    sbi_shutdown(true);
}
