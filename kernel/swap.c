/* Page replacement as an experiment (OSTEP 21 and 22). A window of virtual pages is
 * backed by fewer frames than it needs; the rest live in a "disk" made of reserved RAM
 * plus a delay. Every policy replays the same reference string with real loads and
 * stores, so the faults, the accessed bits and the latencies are all real.
 *
 * Nothing in the running system pages to this: the engine's memory is pinned. */
#include "kernel.h"

#define MAXP 256
#define DISK_US 20

static struct {
    bool on;
    enum pager_policy policy;
    u32 npages, nframes, used, hand;
    u8 *disk[MAXP], *frame[MAXP];
    u16 slot_page[MAXP];                        /* frame -> page; also the FIFO, as a ring */
    struct { u16 page, frame; } fifo[MAXP];
    u32 fifo_head, fifo_len;
    u64 faults, writebacks, hash;
} pg;

static pte_t *pte_of(u32 page)
{
    int l = 0;
    return vm_walk(kernel_root(), PAGER_BASE + (u64)page * PGSIZE, &l, true);
}
static void disk_wait(void) { for (u64 end = rdtime() + us_to_time(DISK_US); rdtime() < end;) cpu_relax(); }

/* If the page has been used since we last looked, forgive it once. */
static bool reprieve(u32 page)
{
    pte_t *pte = pte_of(page);
    if (!(*pte & PTE_A)) return false;
    WRITE_ONCE(*pte, *pte & ~PTE_A);
    sfence_va(PAGER_BASE + (u64)page * PGSIZE); /* or the TLB's copy keeps A set for us */
    return true;
}

static void fifo_push(u16 page, u16 frame)
{
    u32 t = (pg.fifo_head + pg.fifo_len++) % MAXP;
    pg.fifo[t].page = page; pg.fifo[t].frame = frame;
}
static u16 fifo_pop(u16 *page)
{
    u32 h = pg.fifo_head;
    pg.fifo_head = (h + 1) % MAXP; pg.fifo_len--;
    *page = pg.fifo[h].page;
    return pg.fifo[h].frame;
}

static u32 evict(void)
{
    u16 victim; u32 f;
    if (pg.policy == PAGER_CLOCK) {             /* sweep a hand around the frames */
        while (reprieve(pg.slot_page[pg.hand])) pg.hand = (pg.hand + 1) % pg.nframes;
        f = pg.hand;
        victim = pg.slot_page[f];
        pg.hand = (pg.hand + 1) % pg.nframes;
    } else {                                    /* a queue; second chance rejoins the tail */
        f = fifo_pop(&victim);
        while (pg.policy == PAGER_SECOND && reprieve(victim)) {
            fifo_push(victim, (u16)f);
            f = fifo_pop(&victim);
        }
    }
    pte_t *pte = pte_of(victim), old = *pte;
    WRITE_ONCE(*pte, 0);
    sfence_va(PAGER_BASE + (u64)victim * PGSIZE);
    if (old & PTE_D) { disk_wait(); memcpy(pg.disk[victim], pg.frame[f], PGSIZE); pg.writebacks++; }
    pg.hash = pg.hash * 1000003 + victim;
    return f;
}

int pager_fault(u64 va, u64 cause)
{
    if (!pg.on || va < PAGER_BASE || va >= PAGER_BASE + (u64)pg.npages * PGSIZE) return -1;
    u32 page = (u32)((va - PAGER_BASE) / PGSIZE);
    bool store = cause == EXC_STORE_PF;
    pte_t *pte = pte_of(page);
    if (*pte & PTE_V) {                         /* a core that leaves A and D to software */
        WRITE_ONCE(*pte, *pte | PTE_A | (store ? PTE_D : 0));
        sfence_va(va);
        return 0;
    }
    pg.faults++;
    u32 f = pg.used < pg.nframes ? pg.used++ : evict();
    disk_wait();
    memcpy(pg.frame[f], pg.disk[page], PGSIZE);
    pg.slot_page[f] = (u16)page;
    if (pg.policy != PAGER_CLOCK) fifo_push((u16)page, (u16)f);
    WRITE_ONCE(*pte, PA_PTE(va2pa(pg.frame[f])) | PTE_V | PTE_R | PTE_W | PTE_G | PTE_A | (store ? PTE_D : 0));
    sfence_va(va);
    return 0;
}

/* Replay refs (bit 15 marks a store). lat[] gets the latency of each faulting access;
 * returns how many there were. Run pinned to one hart: fences here are local. */
u64 pager_run(enum pager_policy policy, const u16 *refs, u32 nrefs, u32 npages, u32 nframes, u64 *lat, u64 *hash)
{
    memset(&pg, 0, sizeof pg);
    pg.policy = policy; pg.npages = npages; pg.nframes = nframes;
    for (u32 i = 0; i < npages; i++) { pg.disk[i] = page_alloc(0); ASSERT(pg.disk[i]); *(u64 *)pg.disk[i] = i; }
    for (u32 i = 0; i < nframes; i++) { pg.frame[i] = page_alloc(0); ASSERT(pg.frame[i]); }
    pg.on = true;
    for (u32 i = 0; i < nrefs; i++) {
        u32 page = refs[i] & 0x7fff;
        volatile u64 *p = (u64 *)(PAGER_BASE + (u64)page * PGSIZE);
        u64 before = READ_ONCE(pg.faults), t = rdcycle(), v;    /* the fault handler changes it */
        if (refs[i] & 0x8000) { p[1] = i; v = page; } else v = p[0];
        t = rdcycle() - t;
        if (v != page) panic("pager returned page %lu for page %u", v, page);
        if (READ_ONCE(pg.faults) != before) lat[before] = t;
    }
    pg.on = false;
    for (u32 i = 0; i < npages; i++) { WRITE_ONCE(*pte_of(i), 0); page_free(pg.disk[i], 0); }
    for (u32 i = 0; i < nframes; i++) page_free(pg.frame[i], 0);
    sfence_all();
    if (hash) *hash = pg.hash;
    return pg.faults;
}

void pager_bench(void)
{
    static const char *const name[] = { "fifo", "clock", "second-chance" };
    enum { NREF = 6000, NP = 96, NF = 48 };
    u16 *refs = kmalloc(NREF * sizeof *refs);
    u64 *lat = kmalloc(NREF * sizeof *lat), rng = 12345;
    ASSERT(refs && lat);
    for (u32 i = 0; i < NREF; i++) {            /* 80% of references to 20% of the pages */
        rng = rng * 6364136223846793005UL + 1442695040888963407UL;
        u32 r = (u32)(rng >> 33);
        u32 page = r % 10 < 8 ? (r / 10) % (NP / 5) : NP / 5 + (r / 10) % (NP - NP / 5);
        refs[i] = (u16)(page | ((r >> 24) % 4 == 0 ? 0x8000 : 0));
    }
    kprintf("page replacement: %d pages, %d frames, %d references, %d us per disk transfer\n", NP, NF, NREF, DISK_US);
    kprintf("%-14s %8s %10s %10s %10s %10s %10s\n", "policy", "faults", "writebacks", "p50 cyc", "p90 cyc", "p99 cyc", "max cyc");
    for (int p = 0; p < PAGER_NR; p++) {
        u64 n = pager_run(p, refs, NREF, NP, NF, lat, NULL);
        isort(lat, n);
        kprintf("%-14s %8lu %10lu %10lu %10lu %10lu %10lu\n", name[p], n, pg.writebacks,
                lat[n / 2], lat[n * 9 / 10], lat[n * 99 / 100], lat[n - 1]);
    }
    kfree(refs); kfree(lat);
}
