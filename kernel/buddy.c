/* Physical memory: power-of-two blocks from 4 KiB to 2 MiB (OSTEP 17). Blocks split
 * on demand and merge with their buddy when both halves are free, which is how the
 * aligned, contiguous 2 MiB runs that superpages need keep existing. */
#include "kernel.h"

#define POISON 0x5a5a5a5a5a5a5a5aUL

struct page *pages;                         /* one per frame, indexed by pfn - base_pfn */
static u64 npages, base_pfn;
static struct list free_list[MAX_ORDER + 1];
static u64 nfree[MAX_ORDER + 1], free_pages;
static struct spinlock lock;

static u64 page2pa(struct page *p) { return ((u64)(p - pages) + base_pfn) << PGSHIFT; }
struct page *pa2page(u64 pa)
{
    u64 i = (pa >> PGSHIFT) - base_pfn;
    ASSERT(i < npages);
    return &pages[i];
}

static void put_free(struct page *p, int order)
{
    p->state = PG_FREE; p->order = (u8)order; p->ref = 0;
    list_add(&free_list[order], &p->link);
    nfree[order]++;
}
static void take_free(struct page *p) { list_del(&p->link); nfree[p->order]--; p->state = PG_USED; }

void *page_alloc(int order)
{
    ASSERT(order >= 0 && order <= MAX_ORDER);
    spin_lock(&lock);
    int o = order;
    while (o <= MAX_ORDER && list_empty(&free_list[o])) o++;
    if (o > MAX_ORDER) { spin_unlock(&lock); return NULL; }
    struct page *p = container_of(free_list[o].next, struct page, link);
    take_free(p);
    while (o > order) { o--; put_free(p + (1UL << o), o); }     /* give back the upper half */
    p->order = (u8)order; p->ref = 1; p->state = PG_USED;
    free_pages -= 1UL << order;
    spin_unlock(&lock);
    u64 *va = pa2va(page2pa(p));
#ifdef DEBUG
    for (u64 i = 0; i < PGSIZE / 8; i++)                        /* the first page is enough to tell */
        if (va[i] != POISON) panic("page %p written after it was freed: word %lu is %lx", (void *)va, i, va[i]);
#endif
    return va;
}

void *page_zalloc(int order)
{
    void *p = page_alloc(order);
    return p ? memset(p, 0, (u64)PGSIZE << order) : NULL;
}

void page_free(void *va, int order)
{
    struct page *p = pa2page(va2pa(va));
    if (p->state != PG_USED || p->order != order) panic("bad page_free %p: state %d order %d", va, p->state, p->order);
#ifdef DEBUG
    memset(va, 0x5a, (u64)PGSIZE << order);
#endif
    spin_lock(&lock);
    free_pages += 1UL << order;
    u64 pfn = (u64)(p - pages) + base_pfn;
    for (; order < MAX_ORDER; order++) {
        u64 b = pfn ^ (1UL << order);                           /* buddies differ in one bit */
        if (b < base_pfn || b >= base_pfn + npages) break;
        struct page *bp = &pages[b - base_pfn];
        if (bp->state != PG_FREE || bp->order != order) break;
        take_free(bp);
        pfn &= ~(1UL << order);
    }
    put_free(&pages[pfn - base_pfn], order);
    spin_unlock(&lock);
}

void page_get(u64 pa) { __atomic_fetch_add(&pa2page(pa)->ref, 1, __ATOMIC_RELAXED); }
void page_put(u64 pa, int order)
{
    if (__atomic_fetch_sub(&pa2page(pa)->ref, 1, __ATOMIC_ACQ_REL) == 1) page_free(pa2va(pa), order);
}

u64 pages_free(void) { return READ_ONCE(free_pages); }
u64 pages_total(void) { return npages; }
void buddy_stats(u64 out[MAX_ORDER + 1])
{
    spin_lock(&lock);
    for (int i = 0; i <= MAX_ORDER; i++) out[i] = nfree[i];
    spin_unlock(&lock);
}

static bool overlaps(u64 pa, u64 base, u64 size) { return pa < base + size && pa + PGSIZE > base; }

void buddy_init(void)
{
    extern char _kernel_start[], _kernel_end[];
    spin_init(&lock, "buddy");
    for (int i = 0; i <= MAX_ORDER; i++) list_init(&free_list[i]);
    base_pfn = machine.ram_base >> PGSHIFT;
    npages = machine.ram_size >> PGSHIFT;

    /* The frame table itself goes straight after the kernel image. */
    u64 kend = ALIGN_UP(machine.kernel_pa + (u64)(_kernel_end - _kernel_start), PGSIZE);
    u64 table_end = ALIGN_UP(kend + npages * sizeof(struct page), PGSIZE);
    pages = pa2va(kend);
    memset(pages, 0, npages * sizeof(struct page));

    for (u64 i = 0; i < npages; i++) {
        u64 pa = (base_pfn + i) << PGSHIFT;
        bool used = pa < table_end ||                           /* firmware, kernel, this table */
                    overlaps(pa, machine.dtb_pa, machine.dtb_size);
        for (int r = 0; r < machine.nresv && !used; r++)
            used = overlaps(pa, machine.resv[r].base, machine.resv[r].size);
        if (used) continue;
        pages[i].state = PG_USED;
        pages[i].order = 0;
        page_free(pa2va(pa), 0);                                /* merging builds the big blocks */
    }
}
